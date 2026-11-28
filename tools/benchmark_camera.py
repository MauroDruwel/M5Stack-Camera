#!/usr/bin/env python3
"""Measure live MJPEG delivery and still captures in a separate pass."""

import argparse
from contextlib import contextmanager
import http.client
import json
import math
import re
import statistics
import sys
import threading
import time


TIMEOUT = 8
MAX_JPEG = 8 * 1024 * 1024
SOF_MARKERS = {0xC0, 0xC1, 0xC2, 0xC3, 0xC5, 0xC6, 0xC7, 0xC9, 0xCA, 0xCB, 0xCD, 0xCE, 0xCF}


def resolution_of(frame):
    if frame[:2] != b"\xff\xd8" or frame.rfind(b"\xff\xd9") < 2:
        raise ValueError("missing JPEG start or end marker")
    offset = 2
    while offset + 4 <= len(frame) and frame[offset] == 0xFF:
        offset += 1
        while offset < len(frame) and frame[offset] == 0xFF:
            offset += 1
        marker = frame[offset] if offset < len(frame) else 0
        size = int.from_bytes(frame[offset + 1 : offset + 3], "big")
        if size < 2 or offset + 1 + size > len(frame) or marker in (0xDA, 0xD9):
            break
        if marker in SOF_MARKERS and size >= 8:
            height = int.from_bytes(frame[offset + 4 : offset + 6], "big")
            width = int.from_bytes(frame[offset + 6 : offset + 8], "big")
            return width, height
        offset += size + 1
    raise ValueError("missing JPEG frame dimensions")


def validate(frame, expected):
    actual = resolution_of(frame)
    if actual != expected:
        raise ValueError(f"expected {expected[0]}x{expected[1]}, got {actual[0]}x{actual[1]}")


@contextmanager
def get(host, port, path, content_type):
    connection = http.client.HTTPConnection(host, port, timeout=TIMEOUT)
    try:
        connection.request("GET", path)
        response = connection.getresponse()
        media_type = response.getheader("Content-Type", "").partition(";")[0].strip().lower()
        if response.status != 200 or media_type != content_type:
            raise RuntimeError(f"port {port}{path}: HTTP {response.status}, content type {media_type!r}")
        yield response
    finally:
        connection.close()


def read_frame(response):
    while line := response.readline():
        if line.lower().startswith(b"content-length:"):
            length = int(line.partition(b":")[2])
            if not 0 < length <= MAX_JPEG:
                raise ValueError("invalid MJPEG part size")
            while line := response.readline():
                if not line.strip():
                    frame = response.read(length)
                    if len(frame) == length:
                        return frame
                    raise EOFError("incomplete MJPEG frame")
            break
    raise EOFError("live stream closed")


def measure_stream(host, path, expected, seconds):
    arrivals, sizes, invalid = [], [], 0
    with get(host, 81, path, "multipart/x-mixed-replace") as response:
        warm_until = time.monotonic() + 2
        while time.monotonic() < warm_until:
            read_frame(response)
        start = time.monotonic()
        while time.monotonic() - start < seconds:
            frame = read_frame(response)
            try:
                validate(frame, expected)
            except ValueError:
                invalid += 1
            else:
                arrivals.append(time.monotonic())
                sizes.append(len(frame))
        elapsed = time.monotonic() - start
    if not arrivals:
        raise RuntimeError("no valid live frames")
    gaps = sorted((b - a) * 1000 for a, b in zip(arrivals, arrivals[1:]))
    return {
        "fps": round(len(arrivals) / elapsed, 2),
        "seconds": round(elapsed, 2),
        "valid_frames": len(arrivals),
        "invalid_frames": invalid,
        "median_jpeg_kib": round(statistics.median(sizes) / 1024, 1),
        "jpeg_payload_mbps": round(8 * sum(sizes) / elapsed / 1_000_000, 2),
        "p95_frame_gap_ms": round(gaps[math.ceil(0.95 * len(gaps)) - 1]) if gaps else None,
    }


def measure_concurrent(host, live_path, snapshot_path, expected, count):
    changed = threading.Condition()
    stop = threading.Event()
    frames, stream_error = 0, None
    frame_times = []
    samples, failures = [], []

    def drain_stream():
        nonlocal frames, stream_error
        try:
            with get(host, 81, live_path, "multipart/x-mixed-replace") as response:
                while not stop.is_set():
                    validate(read_frame(response), expected)
                    with changed:
                        frames += 1
                        frame_times.append(time.monotonic())
                        changed.notify()
        except (OSError, EOFError, ValueError, RuntimeError, http.client.HTTPException) as error:
            with changed:
                stream_error = str(error)
                changed.notify()

    worker = threading.Thread(target=drain_stream, daemon=True)
    worker.start()
    try:
        with changed:
            changed.wait_for(lambda: frames or stream_error, 2 * TIMEOUT)
            if not frames:
                raise RuntimeError(stream_error or "live stream never delivered a frame")
        measurement_start = time.monotonic()
        for attempt in range(1, count + 1):
            start = time.monotonic()
            try:
                with get(host, 80, snapshot_path, "image/jpeg") as response:
                    frame = response.read(MAX_JPEG + 1)
                    if len(frame) > MAX_JPEG:
                        raise ValueError("snapshot is too large")
                    validate(frame, expected)
                samples.append(time.monotonic() - start)
            except (OSError, EOFError, ValueError, RuntimeError, http.client.HTTPException) as error:
                failures.append(f"snapshot {attempt}: {error}")
            time.sleep(0.3)
        measurement_end = time.monotonic()
        with changed:
            concurrent_frames = [timestamp for timestamp in frame_times
                                 if measurement_start <= timestamp <= measurement_end]
        concurrent_gaps = sorted((b - a) * 1000
                                 for a, b in zip(concurrent_frames, concurrent_frames[1:]))
        concurrent_p95_gap = (
            round(concurrent_gaps[math.ceil(0.95 * len(concurrent_gaps)) - 1])
            if concurrent_gaps else None
        )
        with changed:
            previous = frames
            changed.wait_for(lambda: frames > previous or stream_error, TIMEOUT)
            continued = frames > previous
    finally:
        stop.set()
        worker.join(TIMEOUT + 1)
    return {
        "concurrent_fps": round(len(concurrent_frames) / (measurement_end - measurement_start), 2),
        "concurrent_frames": len(concurrent_frames),
        "concurrent_seconds": round(measurement_end - measurement_start, 2),
        "concurrent_p95_frame_gap_ms": concurrent_p95_gap,
        "snapshots_received": len(samples),
        "snapshots_requested": count,
        "median_snapshot_ms": round(1000 * statistics.median(samples)) if samples else None,
        "max_snapshot_ms": round(1000 * max(samples)) if samples else None,
        "snapshot_errors": failures,
        "stream_continued": continued and stream_error is None and not worker.is_alive(),
        "stream_error": stream_error,
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("camera_ip", metavar="CAMERA_IP", help="IP address or hostname on your LAN")
    parser.add_argument("--firmware", choices=("m5stack", "camerawebserver"), default="m5stack")
    parser.add_argument("--resolution", default="1600x1200", metavar="WIDTHxHEIGHT")
    parser.add_argument("--seconds", type=float, default=30, help="duration of the stream-only test")
    parser.add_argument("--snapshots", type=int, default=10, help="still requests during live view")
    parser.add_argument("--json", action="store_true", help="write structured results to stdout")
    args = parser.parse_args()
    size = re.fullmatch(r"([1-9]\d*)x([1-9]\d*)", args.resolution)
    if not size or not math.isfinite(args.seconds) or args.seconds <= 0 or args.snapshots < 1:
        parser.error("give a WIDTHxHEIGHT resolution, positive seconds, and at least one snapshot")
    expected = tuple(map(int, size.groups()))
    live, snapshot = ("/", "/jpg") if args.firmware == "m5stack" else ("/stream", "/capture")
    try:
        stream = measure_stream(args.camera_ip, live, expected, args.seconds)
        concurrent = measure_concurrent(args.camera_ip, live, snapshot, expected, args.snapshots)
    except (OSError, EOFError, ValueError, RuntimeError, http.client.HTTPException) as error:
        print(f"Benchmark failed: {error}", file=sys.stderr)
        return 1
    if args.json:
        print(json.dumps({"firmware": args.firmware, "resolution": args.resolution,
                          "stream": stream, "concurrent": concurrent}, indent=2))
    else:
        print(f"{args.firmware} at {args.resolution}")
        print(f"Live: {stream['fps']:.2f} fps ({stream['valid_frames']} valid frames in "
              f"{stream['seconds']:.2f} s, {stream['invalid_frames']} invalid), "
              f"median JPEG {stream['median_jpeg_kib']} KiB, "
              f"JPEG payload {stream['jpeg_payload_mbps']} Mbit/s")
        if stream["p95_frame_gap_ms"] is not None:
            print(f"Live frame gap, 95th percentile: {stream['p95_frame_gap_ms']} ms")
        if concurrent["concurrent_p95_frame_gap_ms"] is not None:
            print(f"Live during snapshots: {concurrent['concurrent_fps']:.2f} fps, "
                  f"{concurrent['concurrent_frames']} frames in "
                  f"{concurrent['concurrent_seconds']:.2f} s; "
                  f"95th percentile gap {concurrent['concurrent_p95_frame_gap_ms']} ms")
        print(f"Snapshots while live: {concurrent['snapshots_received']}/{args.snapshots}")
        if concurrent["median_snapshot_ms"] is not None:
            print(f"Snapshot latency: {concurrent['median_snapshot_ms']} ms median, "
                  f"{concurrent['max_snapshot_ms']} ms max")
        print(f"Live frames after snapshots: {'yes' if concurrent['stream_continued'] else 'no'}")
        for error in concurrent["snapshot_errors"]:
            print(f"  {error}")
        if concurrent["stream_error"]:
            print(f"  {concurrent['stream_error']}")
    return int(bool(stream["invalid_frames"] or concurrent["snapshot_errors"] or not concurrent["stream_continued"]))


if __name__ == "__main__":
    sys.exit(main())
