/* PoC-T1: Minimal PNG writer via Windows Imaging Component (WIC).
 * Experimental PoC code -- must not be referenced or copied by src/.
 * SPDX-License-Identifier: MIT */

#ifndef POC_T1_PNG_WRITER_H
#define POC_T1_PNG_WRITER_H

#include <cstdint>
#include <string>

bool poc_save_rgba_png(const std::string &utf8_path,
                       int width,
                       int height,
                       const uint8_t *rgba_pixels);

#endif /* POC_T1_PNG_WRITER_H */
