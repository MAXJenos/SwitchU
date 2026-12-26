#pragma once

namespace switchu::config {

// Tidy sdmc:/config/SwitchU once at boot: delete old log files, obsolete debug
// markers, stray temp/backup files and write a short directory README.
void runConfigCleanup();

} // namespace switchu::config
