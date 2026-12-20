#ifndef UML_PROGRESS_SEQUENCE_LINES_H
#define UML_PROGRESS_SEQUENCE_LINES_H

// Representative yt-dlp stdout lines shared between fake_ytdlp ("progress-sequence" scenario)
// and test_progress_passthrough.cpp (Concern 4 verification). "{DIR}" is replaced with the
// test output directory at runtime.
static const char *const kProgressSequenceLines[] = {
    "[youtube] Extracting URL: https://www.youtube.com/watch?v=jNQXAC9IVRw",
    "[youtube] jNQXAC9IVRw: Downloading webpage",
    "[info] jNQXAC9IVRw: Downloading 1 format(s): 133+140",
    "[info] Writing video thumbnail 39 to: {DIR}\\Me at the zoo [240p].webp",
    "[ThumbnailsConvertor] Converting thumbnail \"{DIR}\\Me at the zoo [240p].webp\" to jpg",
    "[download] Destination: {DIR}\\Me at the zoo [240p].f133.mp4",
    "[download]   0.0% of    1.00MiB at  500.00KiB/s ETA 00:02",
    "[download]  50.0% of    1.00MiB at    1.00MiB/s ETA 00:01",
    "[download] 100.0% of    1.00MiB at    1.00MiB/s ETA 00:00",
    "[download] 100% of    1.00MiB in 00:00:01 at 1.00MiB/s",
    "[download] Destination: {DIR}\\Me at the zoo [240p].f140.m4a",
    "[download]  25.0% of  300.00KiB at  300.00KiB/s ETA 00:01",
    "[download] 100% of  300.00KiB in 00:00:01 at 300.00KiB/s",
    "[Merger] Merging formats into \"{DIR}\\Me at the zoo [240p].mp4\"",
    "Deleting original file {DIR}\\Me at the zoo [240p].f133.mp4 (pass -k to keep)",
    "[EmbedThumbnail] ffmpeg: Adding thumbnail to \"{DIR}\\Me at the zoo [240p].mp4\"",
    "WARNING: [youtube] No supported JavaScript runtime could be found. Only deno is enabled by default.",
    "[download] Downloading item 2 of 3",
    "[download] Destination: {DIR}\\Тест кириллица [360p].f134.mp4",
    "[download]  10.0% of ~  20.00MiB at    1.50MiB/s ETA 00:12 (frag 1/10)",
    "[hlsnative] Total fragments: 45",
    "[download] {DIR}\\Old.mp4 has already been downloaded",
    "[ExtractAudio] Destination: {DIR}\\Old.mp3",
    "ERROR: test error line",
};

#endif // UML_PROGRESS_SEQUENCE_LINES_H
