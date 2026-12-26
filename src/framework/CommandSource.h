// Engine-only helpers. Keep the filesystem ABI unchanged for game and renderer modules.
#pragma once

class idFile;
idFile *FS_OpenCommandFile( const char *path );
bool FS_AllowGuiCommands( const char *path );
