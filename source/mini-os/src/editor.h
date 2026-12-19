#ifndef MINIOS_EDITOR_H
#define MINIOS_EDITOR_H

void editor_run(const char *filename);

/* Run the editor with a fixed file extension and a custom title.
   If ext is non-NULL the file name is normalised to that 8.3 extension
   (e.g. "demo" -> "demo.C"), and the editor shows title_en/title_zh. */
void editor_run_ext(const char *filename, const char *ext,
                    const char *title_en, const char *title_zh);

#endif
