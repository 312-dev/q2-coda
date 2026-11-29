# Library 1: the media library

`q2libd`'s two databases ([q2libd](../libd.md)), read-only to everyone else: open them with SQLite's read-only flag, and read again when they change (each is written whole beside itself and renamed over it, so a reader never sees half a scan; a reader holding the old file open keeps reading the old one). Two changes are made in place, each in one transaction: `servermeta`'s `local`, as an app's Stream Cache gains or loses a copy, and a song's rows taken out of `library.db` by Q2LIB/1's `delete`. The same library is asked over a socket too, [Q2LIB/1](#q2lib1-the-library-socket), for a program that would rather not read SQLite: songs, albums, artists, genres and playlists, search, a song's cover, and a word when the library changes.

| File | Tables |
| --- | --- |
| `/mnt/data/vamp/library.db` | the card's songs, their covers, the card's playlists |
| `/mnt/mmc/.vamp/catalogue.db` | the signed-in servers' songs, less those that are card songs, their offline copies, and the servers' playlists |

**Ids.** A card song's id is below `0x40000000` and stays while its path does. A server song's is `0x40000000 + slot * 0x01000000 + n`, slot 0 to 3 its app's place among the signed-in apps by name: stable while the app's catalogue is, not across a sign-out. [Q2PLAY/1](playback.md) plays either kind by id.

**Paths.** `fileurl` is the path as the Q2 names it (`/mnt/mmc/...`). A server row's is `/mnt/mmc/.<app>/cat/<album id>/<sid>.<suffix>`, a name and not a file: the app fetches it ([server-library](../server-library.md)). A cover's `file` is a JPEG or PNG on the card.

**Offline copies.** `servermeta` has a row for each `servertable` row: its `id`, its app's `app` id, the server's `sid`, and `local`, the path of a whole copy on the card (the app's Stream Cache) or NULL. A server song with a copy plays from it when its app does not answer ([q2playd: Offline copies](../playd.md#offline-copies)).

**Server playlists.** `serverpl` holds each (`app`, `pid` the server's id, `name`); `serveritem` its songs (`app`, `pid`, `pos` from 0 in order, `sid`, and `path`: a synced song's card file, else NULL and the song is the `servermeta` row of that `app` and `sid`).

**Playlists.** `playlist` holds a header row for each (`id` and `cd_num` its number, 1 to 100, `name` its name) and its songs (`id` from 101 in order, `cd_num` the playlist's, the other columns the song's `songtable` row).

## Conformance

The tables and their columns, in order, as a scan writes them; `test/libd.py`'s `test_conformance_library` scans a stand-in card with a signed-in app and compares each file's tables and columns with these blocks, so a column cannot change without this page. Columns beyond these may come in a later Library 1, never fewer.

```schema library.db
songtable: id filename fileurl album songer style name composer albumsonger year track cd_num time time_end time_create Initial bitdepth samprate
vamp_files: fileurl size mtime id
vamp_cover: id file
playlist: id filename fileurl album songer style name composer albumsonger year track cd_num time time_end time_create Initial bitdepth samprate
```

```schema catalogue.db
servertable: id filename fileurl album songer style name composer albumsonger year track cd_num time time_end time_create Initial bitdepth samprate
serverdup: id fileurl
servermeta: id app sid local
serverpl: app pid name
serveritem: app pid pos sid path
```

## Q2LIB/1: the library socket

`q2libd` serves `/run/vamp/lib.sock` (mode 0660, the `library` group's) in the [common shape](README.md#the-common-shape), from a thread of its own, so a scan never holds an answer up. Each command reads the two files as they are at that moment (read-only, `catalogue.db` attached), so an answer is never half of one scan and half of the next. A caller without the `library` permission is answered `err permission` at its hello. Nothing on this socket changes the two files. Five commands write and ask the `library-write` permission too: `lyrics fetch`, a song's `.lrc` beside it on the card; `playlist add`, the Q2's playlists and On-The-Go in stock's `/mnt/data/database.db`; `scan start`, a scan that writes the two files again; `delete`, a song's rows taken out of `library.db` in place (with its file, `music-files` too), or with `q2=N` out of one of the Q2's playlists in stock's `database.db`; and `offline`, a Sync Offline request to a card app.

**A song** is one line, the same for a card song and a server song:

```text
song id=ID title=T artist=A albumartist=AA album=AL genre=G composer=C year=Y track=N disc=N time=S source=SRC [away=1] [sync=0|1]
```

`id` is the song's id in the two files (**Ids**, above), what [Q2PLAY/1](playback.md) plays; `time` the length in seconds; `source` is `card`, or the app id of the server it came from (`servermeta`'s `app`). Text is percent-encoded, an empty value is nothing after the `=`, and a number not known is `0`. A server song that cannot play now, as today's Library greys its row, ends `away=1`: no offline copy, and no app's server up or no link ([q2libd: Songs that cannot play](../libd.md#songs-that-cannot-play)). A server song whose app takes Sync Offline ends `sync=0` (today's row says Sync Offline) or `sync=1` (Stop Syncing Offline, the song in the app's list), as last word; none where today's menu has no such row: a card song, an app whose `q2app` does not say `offline=1`, or one syncing its Entire Library ([Sync Offline](#sync-offline)). <a id="a-group-that-cannot-play"></a>**A group that cannot play**: an `album` or `artist` line (of every listing that gives one) ends `away=1` as today's Library greys an album's or an artist's row, by its name: the catalogue not online as above, and no card song and no server song with an offline copy has that name, an album's as its album, an artist's as its artist or album artist, case aside ([q2libd: Songs that cannot play](../libd.md#songs-that-cannot-play)).

**Order.** Songs are listed by album artist (the artist where there is none), album, disc, track, title, then id, each text case aside: the Library's own album order. Albums by artist then name, artists and genres by name.

**Pages.** A listing takes `from=N` (the first row, from 0) and `count=N` (100 when not given, at most 500); a page shorter than `count` is the last.

| Command | Answer |
| --- | --- |
| `songs [album=A] [artist=A] [genre=G] [source=SRC] [from=N] [count=N]` | the songs that match every filter given, each compared case aside (`artist` is the artist or the album artist), a `song` line each, then `ok` |
| `songs decade=D [from=N] [count=N]` | Years' Play All: the decade D's songs as today's queues them (`era_decade_songs`), the albums in `albums decade=D`'s order, each by disc, track and path, a `song` line each, then `ok`; `err argument` for D not a decade, or with another filter |
| `song ID` | its `song` line, or `err none` |
| `albums name=TEXT [from=N] [count=N]` | Search's Albums ([q2libd: Search](../libd.md#search)): each album name of the music (not the card's `podcasts` and `audiobooks` folders, not an `.m4b`) holding TEXT, case aside, once a name whoever's it is, A to Z, the same `album` lines over all its songs (`first` and `artist` its first in the order above), then `ok` |
| `albums [artist=A] [from=N] [count=N]` | `album name=AL artist=AA year=Y songs=N first=ID` a line, `first` its first song in the order above (for its cover, `art`), ending ` away=1` when no song of its name can play now (**A group that cannot play**, above), then `ok`; songs with no album are in none |
| `albums decade=D [artist=A] [from=N] [count=N]` | the albums of the decade D (1990: 1990 to 1999) as today's Years page lists them ([q2libd: Years](../libd.md#years)), the same `album` lines then `ok`: albums told apart as Cover Flow tells them (the name and album artist case aside, and an album with no album artist by its folder too), the music alone (not the card's `podcasts` and `audiobooks` folders, not an `.m4b`), an album's `year` its tracks' latest (a year tag's first four digits), by year, then name, album artist and folder, case aside; `artist` its first song's album artist (else artist), `first` its lowest disc's lowest track (then path). An undated album is in no decade; `err argument` for a D that is not a whole decade |
| `decades` | today's Years list: `decade year=D albums=N` for each decade with a dated album, N its albums as `albums decade=D` counts them, oldest first, at most 32, then `ok` |
| `artists [from=N] [count=N]` | `artist name=AA albums=N songs=N` a line, the album artist where a song has one (songs with neither are in none), ending ` away=1` as an `album` line does, then `ok` |
| `artists name=TEXT [from=N] [count=N]` | Search's Artists: each song artist of the music (its own artist, not the album artist) holding TEXT, case aside, once a name, A to Z, `artist name=A albums=N songs=N` counting that artist's songs, then `ok` |
| `genres [from=N] [count=N]` | `genre name=G songs=N` a line (songs with no genre are in none), then `ok` |
| `playlists` | the card's playlists, `playlist id=N name=T songs=N`, then the Q2's own (today's firmware's, [The Q2's playlists](#the-q2s-playlists)), `playlist q2=N name=T songs=N` by name, then the servers', `playlist app=APP pid=P name=T songs=N`, then `ok` |
| `playlist id=N`, `playlist q2=N` or `playlist app=APP pid=P` `[from=N] [count=N]` | the playlist's songs in its order, a `song` line each (a song the library does not have is left out), then `ok`; `err none` for no such playlist |
| `playlist otg [from=N] [count=N]` | today's On-The-Go ([The Q2's playlists](#the-q2s-playlists)), its songs in the order added, a `song` line each (one the library does not have left out), then `ok`; empty, just `ok`. It is no row of `playlists`, as today's Playlists page heads its list with it apart |
| `playlist add q2=N ID`, `playlist add new ID` | song ID added to the Q2's playlist N, or to a new one, "New Playlist K" (K the Q2's playlists' count and one, or the first free after it), as today's Add to Playlist adds it: `added q2=N name=T`; `err had` when it is in the playlist already (today's "Already in T"), `err none` for no such song or playlist (or 100 playlists made), `err permission` without `library-write`, `err unwritable` when `database.db` cannot be written |
| `playlist add otg ID` | song ID (a card song or a server song) added to the end of today's On-The-Go, as the hold menu's Add to On-The-Go adds it: `added otg`; `err had` when it is there already (today's "Already in On-The-Go"), and the other errors as `playlist add q2=N` |
| `search TEXT [from=N] [count=N]` | today's Search's songs ([q2libd: Search](../libd.md#search)): the music whose title, artist or album holds TEXT (percent-encoded; ASCII case aside; not the album artist, as today), in the Library's title order (a leading "the", "a" or "an" passed over, "Track 9" before "Track 10"), then `ok` |
| `search-next TEXT` | Search's letter strip ([q2libd: Search next](../libd.md#search-next)): each character that can follow TEXT (percent-encoded, empty for none) and still find a song under `search TEXT`'s rule, `next c=CHAR n=COUNT` a line, CHAR percent-encoded as Vamp API 1 encodes text (a space `%20`, UTF-8 past ASCII as it is) and A to Z given as a to z, COUNT the songs `search` finds for TEXT and CHAR together (title, artist or album holding them, ASCII case aside, the music alone), a song counted once however many fields and places offer CHAR; most songs first, ties by CHAR's bytes, then `ok`. An empty TEXT gives every character the music's titles, artists and albums hold. A CHAR is one UTF-8 character, its case kept past ASCII. At most 20,000 songs holding TEXT are walked, the card's then the servers'; with more, `cut walked=20000` comes before `ok` and the counts are those songs'. `err argument` for more than one word. `search next` is an ordinary search for the word next |
| `about ID` | `about id=ID path=P format=F bits=N rate=N kbps=N size=N copy=P`, Now Playing More's About beside the song's `song` line (`patch/np_about.c` is the reference): `path` the file (a server song's row's name, **Paths** above), `format` its extension as it is (`flac`, `mp3`), `bits` and `rate` the bit depth and sample rate the scan read, `size` the file's bytes, `kbps` the average bit rate from the size and the length, and `copy` a server song's offline copy on the card, whose size it then is (empty: it streams); 0 for what is not known (a server song's depth and rate, the size of one with no copy, a CUE track's bit rate, its size being its file's). `err none` for no such song |
| `art ID` | `art id=ID file=PATH`, the song's cover on the card (`/mnt/mmc/.vamp/covers/...`, JPEG or PNG), or `err none` |
| `lyrics ID` | the song's lyrics, `lyrics id=ID kind=word\|line\|plain source=file\|tag\|server lines=N`, then `line at=MS text=T words=MS:BYTE,...` a line in time order, then `ok`; `err none` for a song with no lyrics or an unknown id; for a server song asked of its server, the answer when the server's comes ([below](#lyrics-from-a-server)), `err offline` when it never does |
| `lyrics fetch ID` | `ok` at once, then the song's lyrics from LRCLIB saved beside it, the outcome a `watch` line ([Lyrics from the network](#lyrics-from-the-network)); `err none` for no such card song, a server song or a CUE track; `err permission` without `library-write`; `err busy` with 16 fetches waiting |
| `lyrics fetch album=AL [artist=AA]` | the same for each card song of the album AL (by AA, the album artist or else the artist, when given), case aside, then the album's end line; `err none` when it has no card song |
| `delete ID [file] [q2=N]` | `ok`: Now Playing More's Delete Song of the song playing, as today's ([q2libd: Delete Song](../libd.md#delete-song)): card song ID out of the library, and with `file` (the confirm's "Also delete source file") its file off the card first. With `q2=N`, when the queue was played from the Q2's playlist N, the song's row leaves that playlist instead, and the library and the card change only with `file`. `err none` for no such card song (a server song too) or with `q2=N` no such row in playlist N, `err argument` for another word or a `q2=` past 99, `err cue` for `file` on a CUE track (its file holds the other tracks), `err permission` without `library-write`, or without `music-files` for `file`, `err unwritable` when the file or `library.db` cannot be changed. The queue's side is [Q2PLAY/1](playback.md)'s `queue drop ID` |
| `offline add ID`, `offline remove ID` | today's Sync Offline and Stop Syncing Offline for server song ID ([Sync Offline](#sync-offline)): `ok` once asked of its app, the outcome a `watch` line; `err none` for no such server song or one with no row to press (`sync=` absent from its line), `err argument` for another word, `err permission` without `library-write` |
| `media` | Library's Podcasts and Audiobooks rows, as today's: `media kind=podcasts\|audiobooks path=P` for each of the card's top-level folders of that name, case aside, the folder's own spelling, then `ok` ([q2libd: Podcasts and Audiobooks](../libd.md#podcasts-and-audiobooks)); none without the folder; then `media kind=root path=P` when today's Folder Root (`[Q2POD] FOLDERROOT`, set on Playback > Library > Folders) names a top-level folder of the card that is there, the folder Folders opens in (none: the card itself) |
| `folder PATH [from=N] [count=N]` | Folder view of the card's folder PATH (`/mnt/mmc/...`, percent-encoded), the page today's Podcasts and Audiobooks rows open, in stock's order ([q2libd: Folder view](../libd.md#folder-view)): its folders, `folder name=N path=P`, then its M3U playlists, `m3u name=N path=P`, then its songs, a `song` line each, then `ok`. Folders stock hides are left out (a name starting with `.`, `lost+found`, `System Volume Information`, `RECYCLER`, `$RECYCLE.BIN`, `lockscreenimage`), and a song is the library's row of a file in the folder itself (a CUE track its row). `err none` for no such folder, `err argument` for a path off the card or with a name that is empty or starts with `.` |
| `m3u PATH [from=N] [count=N]` | Folder view's M3U row opened ([q2libd: Folder view](../libd.md#folder-view)): the playlist file PATH's songs (`/mnt/mmc/...`, percent-encoded, an `.m3u` or `.m3u8`) in the file's order, a `song` line each, then `ok`: each line read as the playlists folder's are (a BOM, `#` lines and blank ones passed over, `\` as `/`, a relative line from the playlist's own folder), a line naming no library song left out. `err none` for no such file, `err argument` for a path off the card, through a `.` name, or not a playlist |
| `scan` | Update Library's state, Storage's row ([q2libd: Update Library](../libd.md#update-library)): `scan state=idle\|running last=T`, `running` while a card scan runs or has been asked for, `T` when the last card scan ended, written (wall seconds, 0 for none) |
| `scan start` | a scan of the card, then of the catalogue, as `SIGHUP` starts one: the `scan` line, `running`; a scan running or asked for already is the one answered, and no second is queued; `err none` with no card mounted, `err permission` without `library-write`. Its end is a `watch` line |
| `watch` | `ok`; then `changed library` when `library.db` is written again, `changed catalogue` when `catalogue.db` is (a scan, or an offline copy gained or lost), looked at every second; `scan state=running last=T` as a card scan starts and `scan state=idle last=T` as it ends, whatever started it, after its files' `changed` lines; each `lyrics fetch`'s outcome; and each `offline` request's (`offline id=ID app=APP state=...`, [Sync Offline](#sync-offline)) |

**Lyrics** are read from what is on the card, as today's firmware reads them (`patch/lyrics.c` is the reference), and a server song's asked of its server ([below](#lyrics-from-a-server)). The sources, in order: the sidecar beside the song, its path with `.lrc` for its extension (then `.LRC`), then the file's own tags as FFmpeg reads them (`lyrics`, any key starting `lyrics-` such as an ID3 USLT frame's `lyrics-eng`, else `UNSYNCEDLYRICS`, case aside); `source` says which answered, and only a text's first 64 KB is read. A text that is not UTF-8 and has no byte-order mark is converted from GB18030, as today's firmware does. A song that is a span of a file (a CUE track) takes its file's sidecar and tags; `lyrics` does not cut a file's lyrics to the track.

<a id="lyrics-from-a-server"></a>**A server song's lyrics** are its offline copy's own (the copy's sidecar, else its tags, `source` saying which), else its server's, as today's firmware has the song's app ask (`source=server`): only for an app whose `q2app` says `lyrics=1`, signed in with a sign-in `q2libd` can use ([q2libd: Lyrics from a server](../libd.md#lyrics-from-a-server)). OpenSubsonic's `getLyricsBySongId` when the server has it, its synced lyrics before its unsynced ones, else Subsonic's `getLyrics` by artist and title; the lines are those of the `.lrc` today's app would write from that answer, so `kind` is `line` or `plain`. The server is asked when `lyrics ID` is: the answer comes on the same connection once the server's does (20 s at most a request), and that connection's later commands are answered after it, in order; other connections are not held up. Ask it on a connection of its own, as `q2ui` does, when other answers must not wait. `err offline`: no Wi-Fi link, as `lyrics fetch` judges it ([Lyrics from the network](#lyrics-from-the-network)), or the server never answered; `err none`: it has none, refused, or the app is not one to ask. Nothing is written to the card.

`kind` is `plain` when the text has no time stamps (every `at` is `-1`, the lines in the text's order), `line` when its lines are timed (`[mm:ss.xx]`, which may stand more than once before a line: the line is listed once for each, in time order, and lines under one stamp, as a translation is, keep the file's order with the same `at`), and `word` when any line also has enhanced-LRC word stamps (`<mm:ss.xx>` inside it). `at` is the line's start in milliseconds. `words` is empty (`words=`) for a line with no word marks; otherwise each mark is its time in milliseconds and the byte offset in the line's text (the percent-decoded UTF-8, stamps removed) where that word starts. Only a line with exactly one line stamp keeps its word marks. Tag lines such as `[ar:Ann]` and `[offset:0]` are dropped, not applied; blank lines are dropped, and spaces at a line's ends.

Which line is current, and how far its words are lit, is the caller's, as today's `patch/lyrics.c` does it (`lyrics_publish` and the page's painter): the current line is the last whose `at` is at or before the playing position; the lit width is interpolated between word marks; the last word lights at 90 ms per letter, at least 800 ms, and is done by the next line's start.

<a id="lyrics-from-the-network"></a>**Lyrics from the network** are fetched as today's manual "Download Cover & Lyrics" and "Get Album Lyrics" get them (`patch/onlinematch.c` is the reference): `q2libd` asks `https://lrclib.net/api/search?track_name=T&artist_name=A` (the song's title and artist, percent-encoded), takes the first result with `syncedLyrics`, its opening credit lines (`[00:00.50] Mix Engineer : Name`) cut, and saves it beside the song as its path with `.lrc` for its extension, UTF-8 with a byte-order mark, written to `.lrc.part` and renamed once whole, so a later `lyrics ID` finds it (`source=file`). When LRCLIB has none and taking the accents off the title or artist changes them (`ø` o, `ł` l, `æ` ae), it asks once more with those. A result with plain lyrics alone is none, as today. `lyrics fetch ID` replaces a sidecar already there (none found keeps it); the album form leaves a song with a `.lrc` or `.LRC` as it is. Fetches run one at a time, in the order asked. Each song's outcome is a `watch` line:

```text
lyrics id=ID state=saved|none|had|offline|busy|unwritable
```

`saved`: written; `none`: LRCLIB has no synced lyrics for it; `had`: the album form found a sidecar there; `offline`: no Wi-Fi link, or LRCLIB never answered (20 s at most a request); `busy`: LRCLIB answered without results (its 503 `ServerOverloaded`), three times 2 s apart; `unwritable`: the card refused the file. Wi-Fi is asked of [Q2NET/1](network.md) first: Smart Wi-Fi's radio off is woken and given 15 s to join, Wi-Fi off is `offline` at once, and the radio is held while LRCLIB is asked. An album stops early as Get Album Lyrics does, after two songs in a row unanswered (a song is asked once more after LRCLIB has answered for another) or at a card that cannot be written, and the songs not asked take that state; then a line ends it, with Get Album Lyrics' counts (`failed`: songs asked and never answered):

```text
lyrics album=AL artist=AA state=done|offline|unwritable saved=N none=N had=N failed=N
```

<a id="the-q2s-playlists"></a>**The Q2's playlists** are today's firmware's, kept where it keeps them: stock's `/mnt/data/database.db` `playlist` table (`patch/playlists.c` is the reference), so a playlist made or filled on either firmware is the same playlist on the other. A header row each, `id` and `cd_num` its number (0 to 99), `filename` and `name` its name, the other text empty and the numbers 0; then its songs, each its song's row copied from `library.db`'s `songtable` or `catalogue.db`'s `servertable` as stock's `batch_add_file` files it (`demo` `0x4ff344`, read from its code, which today's Add to Playlist calls): the id the table's highest or 100, whichever is more, and one, `cd_num` the playlist's, and `bitdepth` and `samprate` 0, as its `toolsInsertDbTable` writes them. A song is in a playlist once, by its path and its CUE span (stock's `checkPlayListExist`). <a id="on-the-go"></a>**On-The-Go** is in the same table, as today's firmware keeps it (`patch/playlists.c`, [internals: On-The-Go](../internals.md#on-the-go)): its songs are rows with `cd_num` 100 and no header row, filed by the same batch add (the hold menu's Add to On-The-Go is `playlist_add(r, ON_THE_GO)`), so `playlist add otg` appends a row as above under `cd_num` 100 and changes no other row: the list an owner made on today's firmware is the same list here, and the other way. `q2libd` reads the table as it is at each command (read-only, `stock` attached) and writes it only for `playlist add` and `delete ID q2=N`, each in one transaction. The card's M3U playlists (`id=N`) are read-only here, as on today's firmware, which only imports them.

<a id="sync-offline"></a>**Sync Offline** is today's hold-menu and Now Playing row for a server song ([internals: Sync offline](../internals.md#sync-offline), `patch/offline.c` is the reference), with today's files, so the app sees the same request from either firmware ([q2libd: Sync Offline](../libd.md#sync-offline)). The state is the app's own list, `/mnt/mmc/.<app>/offline.txt`, a line `<kind>\t<id>\t<name>` an item: the song is chosen (`sync=1`) when a `song` line names its server id (`servermeta`'s `sid`); the first 64 KB are read, and a line `library\tall` (Entire Library chosen) before any of the song's takes the row away. Only an app whose `q2app` says `offline=1` has the row. `offline add|remove ID` asks the app: started through [Q2PKG/1](packages.md)'s `start` when its `/tmp/q2-<app>.browse.sock` is not there, then, once it is, `/tmp/q2-<app>.offline` written whole (beside it and renamed over it), one line `<seq> add song <sid>` or `<seq> remove song <sid>`, seq the time in seconds times 8 and a count from 0 to 7, in 32 bits. The app downloads, keeps the list, and answers `offlineack=<seq> <words>` in its `/tmp/q2-<app>.state`; `q2libd` tells it:

```text
offline id=ID app=APP state=answered|noanswer|unreachable [text=T]
```

`answered`: the app's words, `text` (what today's firmware toasts, at most 159 bytes after the seq); `noanswer`: none within 25 s (today's "<name> didn't answer"); `unreachable`: `q2pkgd` would not start the app (today's "Couldn't reach the app"). One request waits at a time: a new `offline` replaces one waiting, which then has no line. `q2libd` reaches nothing but the app's files and `q2pkgd`.

Not served: the cover half of Download Cover & Lyrics (MusicBrainz's Cover Art Archive and iTunes, which `q2libd`'s own covers do not use).

A command it does not know is `err command`; a filter or number it cannot read, `err argument`.

**A catalogue provider** stays a file, as it is today: an app is in the Library when its card folder holds `catalogue.tsv` and `credentials` ([q2libd: The server catalogue](../libd.md#the-server-catalogue)); Q2LIB/1 adds no way to write one.

### Conformance

`test/libd.py` runs `q2libd` on a stand-in card: `Music/Ann/First/01 Alpha.flac` (Alpha, Ann, album First, album artist Ann, 2001, track 1, a `cover.jpg` beside it), `Music/Bob/b.mp3` (Beta, Bob, album Second, track 7), `loose.wav` (no tags), each a second long; beside Alpha a sidecar `01 Alpha.lrc` (a tag line, one line with word stamps, one line with two line stamps), and Beta with an unsynced `lyrics` tag (an ID3 USLT frame); a card playlist `Road.m3u` (Beta, then Alpha); today's firmware's playlist Gym (Alpha) in stock's `database.db`; and the signed-in app `subsonic` (its `q2app` saying `lyrics=1`) with two songs (`Server<tab>Song` by Sam on Sam's Live, 1999, disc 1, track 3, 200 s, Rock; Other by Sue on B-Sides, track 1, 100 s, Pop) and its playlist `Mix` (the first), signed in to a stand-in server that has unsynced and synced lyrics for `Server<tab>Song` (Hello server at 1 s, Line two at 2.5 s) and none for Other. Each block is replayed on a connection of its own.

```conformance
> Q2LIB/1
< Q2LIB/1 ok
> caps
< caps songs song albums artists genres playlists playlist search art watch lyrics lyrics-fetch playlist-add delete about media folder decades m3u scan search-next playlist-otg offline
> songs
< song id=3 title=loose artist= albumartist= album= genre= composer= year=0 track=0 disc=0 time=1 source=card
< song id=1 title=Alpha artist=Ann albumartist=Ann album=First genre= composer= year=2001 track=1 disc=0 time=1 source=card
< song id=2 title=Beta artist=Bob albumartist= album=Second genre= composer= year=0 track=7 disc=0 time=1 source=card
< song id=1073741824 title=Server%09Song artist=Sam albumartist=Sam album=Live genre=Rock composer= year=1999 track=3 disc=1 time=200 source=subsonic sync=0
< song id=1073741825 title=Other artist=Sue albumartist= album=B-Sides genre=Pop composer= year=0 track=1 disc=0 time=100 source=subsonic sync=0
< ok
> songs from=1 count=2
< song id=1 title=Alpha artist=Ann albumartist=Ann album=First genre= composer= year=2001 track=1 disc=0 time=1 source=card
< song id=2 title=Beta artist=Bob albumartist= album=Second genre= composer= year=0 track=7 disc=0 time=1 source=card
< ok
> songs artist=sam
< song id=1073741824 title=Server%09Song artist=Sam albumartist=Sam album=Live genre=Rock composer= year=1999 track=3 disc=1 time=200 source=subsonic sync=0
< ok
> songs source=card genre=Rock
< ok
> song 2
< song id=2 title=Beta artist=Bob albumartist= album=Second genre= composer= year=0 track=7 disc=0 time=1 source=card
> song 99
< err none
> songs count=x
< err argument
> songs year=2001
< err argument
> songs Ann
< err argument
> shuffle
< err command
```

```conformance
> Q2LIB/1
< Q2LIB/1 ok
> albums
< album name=First artist=Ann year=2001 songs=1 first=1
< album name=Second artist=Bob year=0 songs=1 first=2
< album name=Live artist=Sam year=1999 songs=1 first=1073741824
< album name=B-Sides artist=Sue year=0 songs=1 first=1073741825
< ok
> albums artist=Bob
< album name=Second artist=Bob year=0 songs=1 first=2
< ok
> albums name=s
< album name=B-Sides artist=Sue year=0 songs=1 first=1073741825
< album name=First artist=Ann year=2001 songs=1 first=1
< album name=Second artist=Bob year=0 songs=1 first=2
< ok
> artists name=s
< artist name=Sam albums=1 songs=1
< artist name=Sue albums=1 songs=1
< ok
> decades
< decade year=1990 albums=1
< decade year=2000 albums=1
< ok
> albums decade=1990
< album name=Live artist=Sam year=1999 songs=1 first=1073741824
< ok
> albums decade=2000
< album name=First artist=Ann year=2001 songs=1 first=1
< ok
> songs decade=1990
< song id=1073741824 title=Server%09Song artist=Sam albumartist=Sam album=Live genre=Rock composer= year=1999 track=3 disc=1 time=200 source=subsonic sync=0
< ok
> albums decade=1995
< err argument
> artists
< artist name=Ann albums=1 songs=1
< artist name=Bob albums=1 songs=1
< artist name=Sam albums=1 songs=1
< artist name=Sue albums=1 songs=1
< ok
> genres
< genre name=Pop songs=1
< genre name=Rock songs=1
< ok
> search SONG
< song id=1073741824 title=Server%09Song artist=Sam albumartist=Sam album=Live genre=Rock composer= year=1999 track=3 disc=1 time=200 source=subsonic sync=0
< ok
> search server%09
< song id=1073741824 title=Server%09Song artist=Sam albumartist=Sam album=Live genre=Rock composer= year=1999 track=3 disc=1 time=200 source=subsonic sync=0
< ok
> search b
< song id=2 title=Beta artist=Bob albumartist= album=Second genre= composer= year=0 track=7 disc=0 time=1 source=card
< song id=1073741825 title=Other artist=Sue albumartist= album=B-Sides genre=Pop composer= year=0 track=1 disc=0 time=100 source=subsonic sync=0
< ok
> search-next b
< next c=- n=1
< next c=e n=1
< next c=o n=1
< ok
> search-next bz
< ok
> art 1
< ~ art id=1 file=/mnt/mmc/\.vamp/covers/[0-9a-f]{8}\.jpg
> art 2
< err none
```

```conformance
> Q2LIB/1
< Q2LIB/1 ok
> playlists
< playlist id=1 name=Road songs=2
< playlist q2=0 name=Gym songs=1
< playlist app=subsonic pid=pl1 name=Mix songs=1
< ok
> playlist q2=0
< song id=1 title=Alpha artist=Ann albumartist=Ann album=First genre= composer= year=2001 track=1 disc=0 time=1 source=card
< ok
> playlist id=1
< song id=2 title=Beta artist=Bob albumartist= album=Second genre= composer= year=0 track=7 disc=0 time=1 source=card
< song id=1 title=Alpha artist=Ann albumartist=Ann album=First genre= composer= year=2001 track=1 disc=0 time=1 source=card
< ok
> playlist app=subsonic pid=pl1
< song id=1073741824 title=Server%09Song artist=Sam albumartist=Sam album=Live genre=Rock composer= year=1999 track=3 disc=1 time=200 source=subsonic sync=0
< ok
> playlist id=7
< err none
> watch
< ok
```

About:

```conformance
> Q2LIB/1
< Q2LIB/1 ok
> about 1
< ~ about id=1 path=/mnt/mmc/Music/Ann/First/01%20Alpha\.flac format=flac bits=16 rate=44100 kbps=\d+ size=\d+ copy=
> about 1073741824
< about id=1073741824 path=/mnt/mmc/.subsonic/cat/alb1/sid1.flac format=flac bits=0 rate=0 kbps=0 size=0 copy=
> about 99
< err none
> about x
< err argument
```

Delete Song, from the library alone, and with its file:

```conformance
> Q2LIB/1
< Q2LIB/1 ok
> delete 3
< ok
> song 3
< err none
> delete 2 file
< ok
> songs source=card
< song id=1 title=Alpha artist=Ann albumartist=Ann album=First genre= composer= year=2001 track=1 disc=0 time=1 source=card
< ok
> delete 99
< err none
> delete 1073741824
< err none
> delete 1 files
< err argument
```

Delete Song while today's Gym plays: the song leaves Gym and stays in the library:

```conformance
> Q2LIB/1
< Q2LIB/1 ok
> delete 1 q2=0
< ok
> playlist q2=0
< ok
> song 1
< song id=1 title=Alpha artist=Ann albumartist=Ann album=First genre= composer= year=2001 track=1 disc=0 time=1 source=card
> delete 1 q2=0
< err none
> delete 1 q2=100
< err argument
```

Folder view of the stand-in card's `Music` and of a folder of songs, and an M3U that is not there:

```conformance
> Q2LIB/1
< Q2LIB/1 ok
> folder /mnt/mmc/Music
< folder name=Ann path=/mnt/mmc/Music/Ann
< folder name=Bob path=/mnt/mmc/Music/Bob
< ok
> folder /mnt/mmc/Music/Bob
< song id=2 title=Beta artist=Bob albumartist= album=Second genre= composer= year=0 track=7 disc=0 time=1 source=card
< ok
> folder /mnt/mmc/Music/Cleo
< err none
> folder /mnt/mmc/.vamp
< err argument
> m3u /mnt/mmc/Music/none.m3u
< err none
> m3u /mnt/mmc/Music/Bob
< err argument
```

Podcasts and Audiobooks, on a card with neither folder:

```conformance
> Q2LIB/1
< Q2LIB/1 ok
> media
< ok
> media all
< err argument
```

Add to Playlist, to today's Gym and to a New Playlist:

```conformance
> Q2LIB/1
< Q2LIB/1 ok
> playlist add q2=0 2
< added q2=0 name=Gym
> playlist add q2=0 2
< err had
> playlist add new 1
< added q2=1 name=New%20Playlist%202
> playlist add q2=5 1
< err none
> playlist add q2=0 99
< err none
> playlist add id=1 2
< err argument
> playlist q2=1
< song id=1 title=Alpha artist=Ann albumartist=Ann album=First genre= composer= year=2001 track=1 disc=0 time=1 source=card
< ok
```

Add to On-The-Go, an empty one at first (today's firmware's list carries over whole: `test_q2lib_add_to_on_the_go_appends_to_today_s_store`):

```conformance
> Q2LIB/1
< Q2LIB/1 ok
> playlist otg
< ok
> playlist add otg 2
< added otg
> playlist add otg 1073741824
< added otg
> playlist add otg 2
< err had
> playlist add otg 99
< err none
> playlist otg
< song id=2 title=Beta artist=Bob albumartist= album=Second genre= composer= year=0 track=7 disc=0 time=1 source=card
< song id=1073741824 title=Server%09Song artist=Sam albumartist=Sam album=Live genre=Rock composer= year=1999 track=3 disc=1 time=200 source=subsonic sync=0
< ok
> playlist otg id=1
< err argument
```

Sync Offline for a server song, with no `q2pkgd` on the stand-in card to start its app (the app's side: `test_q2lib_sync_offline_asks_the_song_s_app_as_today_s_firmware_does`):

```conformance
> Q2LIB/1
< Q2LIB/1 ok
> song 1073741825
< song id=1073741825 title=Other artist=Sue albumartist= album=B-Sides genre=Pop composer= year=0 track=1 disc=0 time=100 source=subsonic sync=0
> watch
< ok
> offline add 1073741825
< ok
<* ~ changed (library|catalogue)|scan state=(running|idle) last=[0-9]+
< offline id=1073741825 app=subsonic state=unreachable
> offline add 1
< err none
> offline keep 1073741825
< err argument
```

```conformance
> Q2LIB/1
< Q2LIB/1 ok
> lyrics 1
< lyrics id=1 kind=word source=file lines=3
< line at=1000 text=Hello%20world words=1000:0,1500:6
< line at=2000 text=Again words=
< line at=4000 text=Again words=
< ok
> lyrics 2
< lyrics id=2 kind=plain source=tag lines=2
< line at=-1 text=Line%20one words=
< line at=-1 text=Line%20two words=
< ok
> lyrics 3
< err none
> lyrics 1073741824
< lyrics id=1073741824 kind=line source=server lines=2
< line at=1000 text=Hello%20server words=
< line at=2500 text=Line%20two words=
< ok
> lyrics 1073741825
< err none
> lyrics 99
< err none
> lyrics x
< err argument
> lyrics fetch 99
< err none
> lyrics fetch 1073741824
< err none
> lyrics fetch album=Nowhere
< err none
> lyrics fetch x
< err argument
> lyrics fetch
< err argument
> lyrics fetch album=First year=2001
< err argument
```

Update Library: the state, then a scan asked for and followed on `watch` to its end (the times are the scans' own, so matched as numbers):

```conformance
> Q2LIB/1
< Q2LIB/1 ok
> scan
< ~ scan state=(idle|running) last=[0-9]+
> scan start
< ~ scan state=running last=[0-9]+
> watch
< ok
<* ~ changed (library|catalogue)|scan state=running last=[0-9]+
< ~ scan state=idle last=[1-9][0-9]*
> scan stop
< err argument
```

A hello that is not `Q2LIB/1`:

```conformance
> Q2LIB/2
< err version
```
