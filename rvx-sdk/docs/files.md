# Files

Each extension has a data folder, `/RenewOS/Data/Extensions/<id>/`. eApp games and apps keep their data in `/RenewOS/Data/Games/gamedata_RW/<id>/` and `/RenewOS/Data/Apps/appdata_RW/<id>/`. The calls on this page do not reach those folders. A file name is a path inside the data folder, such as `presets/rock.bin`. A name with a `..` step returns `RV_BAD_ARGUMENT`.

For files the listener copies onto the iPod, an extension names a content folder in its manifest, `content = "Themes"` (or a list). It then reads `/RenewOS/Themes/` with `rv_content_open` and `rv_content_list`, using names such as `Themes/example.rvt`. Content folders are read-only and have one owner. A second extension naming the same folder fails to start and shows Conflict in Settings > Extensions.

`rv_firmware_open` opens the booted firmware, `/RenewOS/Firmware/renewos.bin`, where themes read stock artwork. Handles from `rv_content_open`, `rv_firmware_open` and `rv_asset_open` ([Assets](assets.md)) work with `rv_file_read`, `rv_file_seek` and `rv_file_close`.

For anything else on the disk, use Apple's file functions in `osos-2.0.5.h`, such as `File_OpenLegacyPath` and `File_ReadLegacyHandle`.

| Call | |
|---|---|
| `rv_file_open(self, name, mode, &file)` | opens a path inside the folder with `RV_FILE_READ` or `RV_FILE_WRITE`. Writing creates a missing file and the folders above it. Writing does not truncate an existing file; delete it first to replace it |
| `rv_file_read`, `rv_file_write`, `rv_file_seek`, `rv_file_close` | work on the handle |
| `rv_file_delete` | removes a file |
| `rv_folder_list(self, name, each, arg)` | calls `each(entry, is_folder, arg)` for every entry of a folder; `""` lists the data folder itself |
| `rv_content_open(self, name, &file)` | opens a file of a content folder for reading |
| `rv_content_list(self, name, each, arg)` | lists a content folder, or a folder inside it |
| `rv_firmware_open(self, &file)` | opens the booted firmware image for reading |
