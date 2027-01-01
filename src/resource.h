#pragma once

#define IDI_APPICON             101
#define IDR_GAMESDB             201

// Menu command IDs
#define IDM_FILE_RESCAN         1001
#define IDM_FILE_ADD_DIR        1002
#define IDM_FILE_CLEAR_DIRS     1003
#define IDM_FILE_OPEN_BACKUPDIR 1004
#define IDM_FILE_SET_BACKUPDIR  1005
#define IDM_FILE_EXPORT_CSV     1006
#define IDM_FILE_EXIT           1007

#define IDM_ACT_OPEN_SAVE       2001
#define IDM_ACT_OPEN_INSTALL    2002
#define IDM_ACT_COPY_PATH       2003
#define IDM_ACT_QUICK_BACKUP    2004
#define IDM_ACT_BACKUP_ZIP      2005
#define IDM_ACT_RESTORE_ZIP     2006
#define IDM_ACT_RECYCLE_SAVES   2007
#define IDM_ACT_PCGW            2008

#define IDM_VIEW_ALL_SAVES      3001
#define IDM_VIEW_LEGIT_ONLY     3002
#define IDM_VIEW_CRACK_ONLY     3003
#define IDM_VIEW_UNINST_ONLY    3004
#define IDM_VIEW_SHOW_EMPTY     3005
#define IDM_VIEW_SINGLE_CLICK   3006

#define IDM_HELP_ABOUT          4001

// Dynamic submenu base for multi-save paths (up to 32 paths per game)
#define IDM_OPEN_SAVE_BASE      5000
#define IDM_OPEN_SAVE_MAX       5032

// Child control IDs
#define IDC_LISTVIEW            6001
#define IDC_SEARCH_EDIT         6002
