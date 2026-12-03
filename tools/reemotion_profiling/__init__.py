"""Streaming readers for ReEmotion's versioned binary profiling records.

No third-party dependencies or emulator execution is involved. Access events
are attempts at surviving scalar/GPR/COP helper call sites, not a full bus trace.
"""
from .reader import Header, Record, Profile, FormatError, summarize_accesses, timestamp_points, segment_intervals, gs_records, gs_cpu_intervals, gs_cpu_summary

__all__ = ["Header", "Record", "Profile", "FormatError", "summarize_accesses", "timestamp_points", "segment_intervals", "gs_records", "gs_cpu_intervals", "gs_cpu_summary"]
