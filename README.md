# MusicReader

I wrote this program to solve specific issues I have with viewing PDFs while playing piano. I have mild vision issues, and so it always displays full pages as large as possible - no manual zooming, no large toolbars taking vertical space. And it should be very easy to use - no need for CTRL keys for shortcuts, no elaborate menus or dialogs - everything can be done with a single key press. Searching for files in your pdf collection should be instant. No update service, telemetry, embedded ads, nagware, involuntary email subscriptions. No "are you sure" dialog boxes after every action. 

These may not match your concerns or needs. Oh well, this is for me, I'm just releasing it because I'm sure at least some people have these concerns. 

## WARNING
I do not want to deal with UI while playing piano and using this program. So, if you edit a PDF it is saved nearly instantly. The code is robust, but not perfect. If you lose power, unplug an external drive that the file lives on, etc, the file may be corrupted, I do not try to journal everything. And, I didn't write the PDF software, I am using a 3rd party muPDF, which will have its own bugs. KEEP BACKUPS. Seriously.

## Scores displayed full page and as big as possible

* Sheet music is tall and narrow, monitors are short and wide. Hence I prioritize using all the vertical space for the music only. Tabs for multiple documents, bookmarks, even the toolbar are placed on the left by default. You can even hide the menu and status bar to gain more height.

  To expand on this - i wear glasses due to horizontal astigmitism. This makes ledger lines blurry for me. The larger and crisper the sheets, the easier sight reading is. Just shrinking the page a bit, even though I'd say it is still legible, slows me down as it takes just a bit longer to process. 

*  Sheet music often has wide borders, which are not needed on a computer, as the app acts like the border. MusicReader has a mode that detects borders in sheet music and zooms in to show only the music (does not perform well on noisy scans of old, yellowed sheets).

* PDF readers make you zoom in and out, they show partial pages, I hate fighting with all of that. This app always shows the full page.

* PDF readers have all kinds of toolbars, menus, and features, none which we need. I put my toolbar and tabs on the side, to reserve vertical space for the score. You can hide the menu, status bar, and toolbar, and go fullscreen with F11.

* Most shortcuts are single key, no CTRL or ALT needed (undo/redo use CTRL+Z/Y for compatibility). For example, create a bookmark by pressing B, and immediately start typing the name of the bookmark. Search IMSLP by pressing I. Change view mode by pressing V. Zoom to hide the border by pressing Z, and Z again to un-zoom. 


## Better Page Turns

MusicReader has a 2 page mode that shows left/right pages side by side. We all have sheet music where a 16 bar movement in a suite starts at the bottom of the right page, requiring an immediate page turn. There is no reason to emulate a bound book, and so MusicReader has options that lets you move forward one page at a time - put the start of the movement on the left page, and now you can see the entire piece on one screen, no page turn required. You can use the left/right arrow keys to advance by one page, or use the Page Step shortcut to toggle whether page up/down keys turn 1 or 2 pages at a time (in two page mode only, it is always 1 page if in single page mode).

## Editing

This isn't well supported yet, but you can edit bookmarks. If you need to make bigger changes, you can open it in your system's default PDF editor with a right mouse click, and then when you have saved it in the external editor, press F5 to refresh the file in MusicReader (F5 - just like in a web browser).

## Fast File Search and Management

I don't like apps that put my files in a proprietary storage system. I also don't like navigating directories using Explorer. MusicReader has a fast file search that indexes all your PDFs in a directory of your choice (including all sub-directories), and allows you to instantly find the file you want. You can also use the standard Windows open file dialog if you prefer.

It is blazingly fast, and lets you type incomplete names. For example, if you want to find Bach's prelude 934, but don't quite remember what how you named, you can type 'bac 934' and it will match any file that has those characters in the name. So 'bac' will match 'Bach', and '934 will match 'bwv-934', 'prelude_934.pdf', etc. Search is applied to folder and file names, so sheet_music\bach\934-my-homework.pdf will match 'bach 934' as well, even though 'bach' is in the folder name and 934 is in the file name. 

## Musescore Integration

If you have MuseScore you can either export it to an pdf from this program, or even create a book from many musescore files. The latter is poorly documented in documentation\mrb_format.md. I'll be adding the ability to open a MuseScore file directly w/o exporting very soon. Go to settings if MuseScore is installed but this app doesn't find it, you can give it the path to MuseScore4.exe (the current version at the moment of writing, but you can use any version you want). 


## Future Plans

I do want to be able to add text annotations, and to have the concept of a playlist, which would be useful for a performance. Support for a musical font to allow adding convience naturals, etc. A dream would be the ability to reflow systems across pages, I've worked on it but it is far from ready for deployment. It is not internationalized at all, though I have tested sheet music with non western characters in the file names. If others end up using it, a help system and perhaps a tutorial are needed. Maybe I'll add an installer at some point, but I'll leave the portable version available.

## And Nothing Else

No phone home. No ads. No cloud. No features you don't need. No forced updates. No app store. It currently doesn't even "install", you just unzip it wherever you want and run it. Delete the folder and it's gone.

Ask me to add a feature, I'll probably say no, even if you offer to write it. Lean and mean, just do the one thing of displaying sheet music.
