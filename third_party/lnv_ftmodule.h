/* FreeType modules built for Lunivect (selected through FT_CONFIG_MODULES_H, FreeType's
 * docs/CUSTOMIZE): TrueType and OpenType/CFF fonts, including variable fonts and colour tables
 * (sfnt), the PostScript hinter and auto-hinter, and the anti-aliasing rasterizer. Type 1, CID,
 * PFR, Type 42, Windows FNT, BDF and PCF fonts, the monochrome and SDF renderers and the SVG
 * renderer are left out. Must match the sources compiled in third_party/CMakeLists.txt.
 * SPDX-License-Identifier: MIT */
FT_USE_MODULE( FT_Module_Class, autofit_module_class )
FT_USE_MODULE( FT_Driver_ClassRec, tt_driver_class )
FT_USE_MODULE( FT_Driver_ClassRec, cff_driver_class )
FT_USE_MODULE( FT_Module_Class, psaux_module_class )
FT_USE_MODULE( FT_Module_Class, psnames_module_class )
FT_USE_MODULE( FT_Module_Class, pshinter_module_class )
FT_USE_MODULE( FT_Module_Class, sfnt_module_class )
FT_USE_MODULE( FT_Renderer_Class, ft_smooth_renderer_class )
