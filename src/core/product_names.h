// What the product is called and whose it is, as plain text macros: the one place these words are
// written down. Shared by the C++ code (through core/product.h) and the resource scripts under res.
// The resource compiler reads #define lines and little else, so there must be nothing else in here.
//
// In C++ a macro takes on the kind of the literal beside it:  L"" TW_PRODUCT_NAME L".lnk"
#ifndef TW_PRODUCT_NAMES_H
#define TW_PRODUCT_NAMES_H

#define TW_PRODUCT_NAME "Task Warden"   // as people read it: titles, folders, the entry under Apps
#define TW_PRODUCT_ID "TaskWarden"      // where a name must be one word: kernel objects, registry keys, window classes
#define TW_PRODUCT_GUI_EXE "taskwarden.exe"
#define TW_PRODUCT_CLI_EXE "tw.exe"
#define TW_PRODUCT_PUBLISHER "CODE S.A.R.L"
#define TW_PRODUCT_HOMEPAGE "https://github.com/Code-S-A-R-L/task-warden"
// The year is that of the first publication, which is what a copyright notice states: it does not
// change with the build.
#define TW_PRODUCT_COPYRIGHT "Copyright (C) 2026 " TW_PRODUCT_PUBLISHER

#endif
