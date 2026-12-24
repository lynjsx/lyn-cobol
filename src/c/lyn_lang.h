#ifndef LYN_LANG_H
#define LYN_LANG_H

/* What differs between the languages that share this core: the two ends of their file names, and the command. Both mean the
 * same: lyn_ext_len says whether a name has one, lyn_source_target where a component is. "extension" in lyn.json (without the
 * dot) says which one the generators write, LYN_EXT when it isn't there. (The version is
 * in cobol/lyn-core.cob: lyn_cob_version) */
#define LYN_EXT        ".lyncb"
#define LYN_EXT_2      ".lcob"
#define LYN_EXTS       LYN_EXT " or " LYN_EXT_2
#define LYN_TOOL       "lyncb"
#define LYN_FILES_UPPER true               /* do the files of pages begin with a capital? */

#endif
