#pragma once

class Library;

enum class LibraryRemovalType {
    KeepTracks,
    HideTracks,
    PurgeTracks
};

enum class FocusWidget {
    None,
    Searchbar,   // Try not to change the position/order of the library widgets,
    Sidebar,     //
    TracksTable, // tracks table or a feature root view (WLibraryTextBrowser)
    ContextMenu, // See LibraryControl::getFocusedWidget() for detailed descriptions
    Dialog,
    SearchRelatedMenu,
    Unknown, // Unknown skin widget or unknown window
    Count    // Used for setting the number of PushButton states of
             // m_pFocusedWidget in librarycontrol.cpp
};

/// andy-custom CP235: what plugging the external drive in or out did.
struct DriveStemsSummary {
    /// Shown, hidden or switched between laptop and drive.
    int numChanged = 0;
    /// New stems on the drive, adding them starts now.
    int numToAdd = 0;
    /// Done, that many are new in the library.
    int numAdded = 0;
    /// CP249: copies on the drive that were moved like the stems on the laptop, and the
    /// ones where that didn't work.
    int numMovedOnDrive = 0;
    int numNotMovedOnDrive = 0;
    /// The drive is there, but doesn't look like one of the music folders.
    bool isUnknownLayout = false;
};

struct LibraryScanResultSummary {
    QString durationString;
    bool autoscan;
    int numNewTracks;
    int numMovedTracks;
    int numMissingTracks;
    int numNewMissingTracks;
    int numRediscoveredTracks;
    int tracksTotal;
};
