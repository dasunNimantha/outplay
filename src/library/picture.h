#pragma once
/* Pictures and PDF pages as RGBA pixels: for the photo viewer, the PDF reader and thumbnails.
 * Photos: JPEG, WebP, TIFF, HEIC and AVIF (tiled grids assembled, HEIF rotation applied) through FFmpeg (JPEG decoded at 1/2, 1/4 or 1/8 size when that
 * is still big enough, so a 48 MP photo never needs 190 MB), PNG, GIF and BMP through stb_image, which
 * the TV's FFmpeg lacks; turned upright by the EXIF orientation. PDFs: the TV's own PDFium
 * (libpdfium.so.1, loaded at run time), one call at a time as PDFium isn't thread-safe. */
#include <stdbool.h>
#include <stddef.h>

/* Whether a file name is a picture (by extension) or a PDF. */
bool picture_is_photo(const char *name);
bool picture_is_pdf(const char *name);
/* The file's picture fitted inside max_w x max_h (aspect kept, never enlarged), upright. malloc'd RGBA;
   NULL with error filled when it can't be read. full_w/full_h (may be NULL): its size before fitting. */
unsigned char *picture_load(const char *path, int max_w, int max_h, int *w, int *h, int *full_w, int *full_h, char *error,
                            size_t error_size);

typedef struct PdfDocument PdfDocument;

/* False when this TV (or the laptop) has no PDFium. */
bool pdf_available(void);
PdfDocument *pdf_open(const char *path, char *error, size_t error_size);
int pdf_page_count(PdfDocument *document);
/* In points. */
bool pdf_page_size(PdfDocument *document, int page, double *width, double *height);
/* The page drawn at w x h on white: malloc'd RGBA, NULL on failure. */
unsigned char *pdf_render(PdfDocument *document, int page, int w, int h);
void pdf_close(PdfDocument *document);
/* A file's first page fitted on a w x h canvas (for thumbnails): malloc'd RGBA. */
unsigned char *pdf_thumbnail(const char *path, int w, int h, char *error, size_t error_size);
