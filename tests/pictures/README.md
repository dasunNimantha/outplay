Test pictures for `tests/picture_tests.c`, made with pillow-heif (libheif 1.23) and ffmpeg's libaom:
four quadrants (red, green / blue, white) and a yellow bottom-right corner.

- `grid.heic`: 1920x1440 stored as 512x512 tiles (the last row and column cropped), as iPhones do
- `rotated.heic`: the same, marked (HEIF `irot`) to be shown turned 90 degrees clockwise: 1440x1920
- `single.heic`: 640x480, one HEVC picture
- `photo.avif`: 640x480, one AV1 picture
- `orientation-2.heic`, `-4`, `-5`, `-7`: 640x480 marked mirrored (`imir`, with `irot` for 5 and 7) as
  EXIF orientations 2, 4, 5 and 7 are
