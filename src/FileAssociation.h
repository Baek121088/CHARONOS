#pragma once

// Makes .frvm open with this executable and registers CHARONOS in Windows Explorer's
// "Open with" list for major video formats (.mp4, .mov, .mkv, .avi, .webm, etc.) at
// user scope (HKCU\Software\Classes + RegisteredApplications, no admin rights needed).
// Video extensions are NEVER hijacked as default; CHARONOS only appears in "Open with".
// With makeDefault false, .frvm is also added to "Open with" only (CHARONOS Lite).
// Returns true if any registry entry had to be added or updated.
bool registerFrvmAssociation(bool makeDefault = true);
