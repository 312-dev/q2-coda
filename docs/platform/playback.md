# Q2PLAY/1: playback

`q2playd`'s socket, `/run/vamp/play.sock` ([q2playd](../playd.md)), in [the common shape](README.md#the-common-shape). What plays, the queue and the volume; what it sends the player for each is in [q2playd: Commands](../playd.md#commands).

| Command | Answer |
| --- | --- |
| `play AT SHUFFLE N [from=KIND:NAME]`, then N lines of one song id each | `ok` once the N ids are read (`err play` for an N outside 1 to 20000, an AT outside the list or a `from=` of another shape, and then no ids are read). A new queue from the song at AT; SHUFFLE 1 plays that one first and the rest in a random order, each once. `from=` says where the queue came from, for Up Next's "From NAME" heading (`queue list`'s `from=`): KIND a word of 1 to 15 lowercase letters the client chooses (`album`, `playlist`, `artist`, `genre`, `folder`, `search`, `page`, ...), NAME free text, percent-encoded, which may be empty; a bare `from=`, or none, names nothing. A field this service does not know is passed over |
| `play paths AT SHUFFLE N [app=ID] [from=KIND:NAME]`, then N lines of one card path each | `ok` once the N paths are read: a new queue of those songs, as `play`'s ids are (AT, SHUFFLE and `from=` the same), a card app's songs that need not be in the library ([q2playd: An app's queue](../playd.md#an-apps-queue)). Each line is one word, the path percent-encoded as [Q2LIB/1](library.md)'s `folder PATH` is ([Path words](#path-words)). Each decoded path must be a song on the card's music: under `/mnt/mmc/`, no `..` segment, no segment led by a dot but the app's own folder first (`.ID`, when `app=ID` names a card app the caller may play for: root any, a package's user its own id alone; never one of the firmware's own folders), the same for the file it resolves to, a file of a kind the player plays. `err play` for a line that is not, a song not there (nothing changes), or as `play`'s head is refused, and for an `app=` the caller may not name, and then no lines are read. A song queued by its path is `id=0` in `now` and in `queue list`; capability word `play-paths` |
| `play folder SONG [order=name] [app=ID] [from=KIND:NAME]` | `ok`: a card app's `local` row's song ([internals: Card apps](../internals.md#card-apps)): the songs directly in its folder that `play paths` would take, newest first or with `order=name` (the row's `album` context) by name, played from SONG (one percent-encoded word, [Path words](#path-words)), as today's local row plays its folder. `err play` for a SONG not among them or one `play paths` would refuse; capability word `play-folder` |
| `queue next N`, `queue last N`, then N lines of one song id each | `ok` once the N ids are read: Play Next puts them after the song playing, Play Last after Playing Next's songs (after the last once 64 are queued), as today's Vamp; with nothing queued they are loaded as the queue, not started. `err queue` while a source or an app's list plays (they keep their own), or with none of the ids taken; `err queue next N` for an N outside 1 to 20000 |
| `queue drop ID` | `ok`: Delete Song's queue half, after [Q2LIB/1](library.md)'s `delete ID` took the song out of the library ([q2playd: Delete Song](../playd.md#delete-song)): the place playing, which must be song ID's, out of the queue (its other places stay), and the song then at that place started, playing even from a pause, or with the last place deleted the new last; with no song left nothing plays. `err queue drop ID` when ID is not the song playing, while a source or an app's list plays |
| `queue list FROM N` | Up Next's rows ([q2playd: Up Next](../playd.md#up-next)): `queue at=P total=T next=K wrap=W from=KIND:NAME`, then a `song pos=I id=ID` line for each place FROM to FROM+N-1 there is, in play order (a shuffle's: the places before P are the songs it played, most recent last), then `ok`. P is the place playing (or paused, or where a stopped queue stands), T the queue's length, K how many places after P are Playing Next (the songs `queue next` and `queue last` put there, at most 64): places P+1 to P+K, the ones past P+1 with today's bump arrow. W is 1 when the queue's end starts it again in order (Repeat All): the listing then goes on past T-1 with places 0 to P once more, list places T to T+P, each `song pos=I id=ID again=1` with I its real place, and a song queued by its path ([q2playd: An app's queue](../playd.md#an-apps-queue)) `id=0 path=PATH`, the path percent-encoded, before any `again=1` (the one `queue play` takes); 0 otherwise, a shuffle's next pass included, which is drawn only at its end. `from=` is the last `play`'s, as it named it (KIND, `:`, NAME percent-encoded), or empty (`from=`) for a queue no `play` named: a play without it, Play Next into nothing, a command-queue play, the queue kept at the start; Up Next then heads the rows "Next in Queue", as today's does without a source. An older service's head lacks `wrap=` and `from=` (fields, not commands, so no `caps` word): no lap and no source. `err queue list FROM N` for N outside 1 to 500, a FROM below 0, while a source or an app's list plays. Nothing queued: `queue at=0 total=0 next=0 wrap=0 from=`, `ok`. The listing moves with every `now` a `watch` delivers; Up Next asks again then, as today's takes its rows again once a second |
| `queue move FROM TO` | `ok`: Playing Next's place FROM (0 its first) to TO, the rest of the order as it was: Up Next's bump (TO 0) and its lift. `err queue move FROM TO` for a place not in Playing Next |
| `queue remove POS` | `ok`: the song at place POS leaves the queue, the one playing never (`err queue remove POS`, as for a place there is not) |
| `queue clear` | `ok`: Playing Next's songs leave the queue; the song playing plays on |
| `queue play POS` | `ok`: the song at place POS plays, a row of Up Next pressed; the one playing plays on (resumed if paused). Under Shuffle, or from Playing Next, it moves to the place after the one playing first, so the songs it jumped stay to come; in order the queue plays on from it. `err nooutput` with nothing to play to; `err queue play POS` for a place there is not |
| `mode SHUFFLE REPEAT` | `ok`: shuffle 0 or 1, repeat 0 Off, 1 One, 2 All, -1 leaving either; saved as Now Playing's two controls save them ([q2playd: The play mode](../playd.md#the-play-mode)). `err mode S R` for another value |
| `toggle`, `pause`, `resume` | `ok` |
| `next`, `previous` | `ok`; `previous` more than 3 s into a song starts it again |
| `seek S` | `ok`, to S seconds |
| `scan D` | `ok`: a held Next (D 1) or Previous (D -1) scans the song, faster the longer it is held, as the Q2's own buttons do ([q2playd: Scan](../playd.md#scan)); the same word again within 2 s keeps it going, and D 0 is the release, the song playing on from where the scan reached. With no word for 2 s the release was lost and the scan stops. `err scan D` with nothing loaded, while a source plays, or for another D |
| `volume V` | `ok` for 0 to 100 (capped at the Q2's Max Volume, saved), else `err volume V` |
| `stop` | `ok`; nothing plays |
| `retry` | `ok`: the app whose song the queue waits for (`wait=1`) tries it again now, told in its `/tmp/q2-<id>.retry` as today's Now Playing's Retry tells it. `err retry` with nothing waited for. Skip is `next`, which keeps waiting on that song as today's Next does |
| `now` | a `now` line |
| `watch` | `ok`; then a `now` line at each change, at most twice a second |
| `source URL [title=T] [artist=A] [album=B]` | `ok`, or `err source` for a URL that is not `http://` or `https://` or holds a byte below `0x21`, `\|` or `0x7f` once decoded. Plays the URL with [audio focus](#audio-focus), the queue put aside; the URL and the fields are free text, percent-encoded (a URL's `=` and `%` too), a field this service does not know passed over |
| `source pcm [title=T] [artist=A] [album=B]` | `ok`: a source as above whose sound the holder writes into `/run/vamp/play.pcm`, a FIFO, as a WAV of no stated length ([q2playd: A PCM source](../playd.md#a-pcm-source)); `q2tuner`'s receiver |
| `source song ID [at=S]` | `ok`: a source as above whose song is the library's song ID (a card song, or a server song's offline copy) from S seconds (0 without `at=`), a clip for a game ([q2playd: A song's clip](../playd.md#a-songs-clip)): `now` shows no title, artist or album, and no play is counted. `err source` for no such song, a server song with no offline copy, a CUE track, or another line; capability word `source-song` |
| `focus` | `focus source=S held=H`: S 1 while a source plays, H 1 when it is this connection's |
| `focus release` | `ok`, the source stopped and the queue given back; `err focus release` from a connection that holds none |
| `output` | `output dac`, `output bluetooth` or `output bluetooth soft`: where the music goes |
| `output dac`, `output bluetooth [soft] [dev=MAC]` | `ok`. The DAC, or a Bluetooth headset through bluealsa at unity (its own level is the volume: q2btd's absolute volume) or at the player's gain (`soft`); `dev=` names the headset, whose Volume Limit then caps the volume, read again each time the line names it ([playd: Bluetooth Volume Limit](../playd.md#bluetooth-volume-limit)). A song loaded starts again where it is heard; each output keeps its own volume. Sent by [q2btd](bt.md), not meant for apps |
| `rating ID` | `rating id=ID stars=S liked=L`: song ID's stars (0 to 5) and like (0 or 1), ID 0 the song playing (its id then, 0 for one played as a path); `err rating` for no such song, or with ID 0 nothing that can be rated playing (a source's URL) |
| `rate N ID` | `ok`: N stars for song ID (0 the song playing), 0 taking them out; `err rate` for N past 5, no such song, the table full or not written |
| `like L ID` | `ok`: song ID (0 the song playing) liked (L 1) or not (L 0); asking for what it is already is `ok`; `err like` otherwise |
| `album N ID` | `ok`: song ID's album made a favourite (N 5), which likes its songs, or not (N 0), which takes them out; `err album` for another N or no such song |
| `plays [count=N]` | today's Most Played ([q2playd: Most Played](../playd.md#most-played)), from the [play counts](../playd.md#play-counts) today's Vamp keeps: `played id=ID plays=N` for each of the library's songs counted, ending `away=1` for a server song that cannot play now, as a [song line](library.md) does (card and server songs; a song of the card's Podcasts or Audiobooks, or an `.m4b`, is not music and never listed), most plays first and among equal counts the most recently counted first, the 100 most played or the first `count` (1 to 100), then `ok`; `err plays count=N` for another N |
| `plays min N` | the same lines in the same order for every counted song with N plays or more (N from 1), with no cap of 100 (the counts hold 512 songs at most), then `ok`: what a game needs to leave the songs played often out (Caller Ten's Deep cuts); `err plays min N` for another N; capability word `plays-min` |
| `rated stars=LO-HI`, `rated liked=1` | today's Ratings lists ([q2playd: The Ratings lists](../playd.md#the-ratings-lists)): `rated id=ID stars=S liked=L` for each card and server song with LO to HI stars (Top Rated `4-5`, All Rated `1-5`, Disliked `1-1`), or for each liked song whatever its stars (Loved), most stars first, then the Library's title order, ending ` away=1` as a `played` line does for a server song that cannot play now, then `ok`. `err rated ...` for an LO below 1, above HI, or an HI past 5 |
| `rated albums` | the Ratings menu's Albums: `album first=ID hearts=N` for each album of music with 1 to 5 hearts, `first` its lowest disc's lowest track, most hearts first, then by name in the title order, then `ok` |
| `click wheel`, `click button`, `click beep` | `ok`: the Clicker's click mixed into what the player plays ([q2playd: Key Tone](../playd.md#key-tone)); whoever holds the player (the queue or a source); `err click` with no player |
| `eq` | `eq on=O mode=M`: O 1 while an EQ plays; M `off`, `3eq` (the three-band EQ) or `peq` (the parametric EQ) |
| `eq on`, `eq off` | `ok`: the EQ switch, Control Center's EQ circle ([q2playd: The EQ switch](../playd.md#the-eq-switch)). `on` plays the parametric EQ, or keeps an EQ already playing; `off` plays none. `err eq on` or `err eq off` when the state cannot be saved |
| `eq state` | The EQ page's state ([q2playd: EQ bands and presets](../playd.md#eq-bands-and-presets)): `eq on=O mode=M preamp=P auto=A balance=B bands=N name=NAME` (the parametric EQ's preamp in dB, with A 1 Auto's cut, the one its bands need at every rate, worked out again at each change and at the start; A 1 on Auto, its balance in dB, above 0 the left quieter, N its bands in use, NAME the preset last loaded while it is still what is saved, else empty), then `band i=I on=E type=T freq=F gain=G q=Q` for each band in use (E 0 off, 1 both channels, 2 left, 3 right; T 0 peaking, 1 low shelf, 2 high shelf, 3 low pass, 4 high pass, 5 band pass, 6 notch, 7 all pass), then `eq3 low=L mid=M high=H preamp=P` (the three-band EQ's gains and its cut), then `ok`. Numbers in the fewest digits that read back exactly |
| `eq band I [on=E] [type=T] [freq=F] [gain=G] [q=Q]` | `ok`: band I (0 to 29; past the tenth only one past the last in use, which it then counts) changed and applied: G a 0.5 dB step from -24 to 24 on a peaking or shelf band, which turns an off band on; F clamped to 20 to 20000 Hz and Q to 0.1 to 10 (a notch's 30). `err eq band ...` for anything else, nothing changed |
| `eq preamp P`, `eq preamp auto`, `eq balance B` | `ok`: the parametric EQ's preamp (12 to -24 dB in 0.5 dB steps, or Auto, the cut for every rate) or balance (-12 to 12 in 0.5 dB steps); a preamp is also kept in the card's preset last loaded. `err ...` for another value |
| `eq 3eq L M H` | `ok`: the three-band EQ's gains, each -6 to 6 dB in 0.5 dB steps; over a parametric EQ playing the three-band EQ takes over. `err eq 3eq ...` for another value |
| `eq mode M` | `ok`: M `off`, `3eq` or `peq` plays. `err eq mode M` for another M |
| `eq reset` | `ok`: the parametric EQ back to its defaults (ten bands off, Auto) |
| `eq preset list` | `preset card=NAME` for each of the card's presets (`/mnt/mmc/EQ/NAME.txt`, Equalizer APO text), then `preset stock=NAME` for the Q2's eight, then `ok` |
| `eq preset load card=NAME`, `eq preset load stock=NAME` | `eq loaded skipped=N what=W`: the preset is the parametric EQ's, the mode kept; N lines of the file left out, the first named W. `err eq preset load line=L why=W` for a file that does not read, `err eq preset load ...` for no such preset |
| `eq preset save NAME [replace]` | `ok`: the parametric EQ saved as `/mnt/mmc/EQ/NAME.txt`; `err exists` for a name taken without `replace`, `err eq preset save ...` with no card or for a name the card cannot hold |
| `eq preset rename OLD NEW`, `eq preset delete NAME` | `ok`; `err exists` for a NEW another preset has, `err ...` for no such preset or a name the card cannot hold |
| `speed` | `speed mode=M folder=F`: the song playing's play speed, M 0 normal, 1 1.25, 2 1.5 and 3 2 times; F 1 when its folder keeps it, 0 for a song with no folder (a stream). `speed mode=0 folder=0` with nothing playing |
| `speed M` | `ok`: the song playing at M (0 to 3) from now on, and every song in its folder from their start, as today's Vamp keeps it ([q2playd: Speed](../playd.md#speed)); a song with no folder takes it for itself alone. `err speed M` for another M, with nothing playing, or when the folder's speed cannot be saved |
| `ab a [S]`, `ab b [S]`, `ab off` | `ok`: A-B Repeat, as today's Now Playing More sets it ([q2playd: A-B Repeat](../playd.md#a-b-repeat)): point A, then point B, at S seconds into the song or, with no S, the second playing; from then on the song plays from B back to A, again and again, until `ab off`, another song, a stop or a source clears both. `err ab ...` with nothing loaded, while a source plays, for B with no A or not after A, or for S past the song's length |
| (any start) | `err nooutput` for a `play`, a `resume` or `toggle` from a pause or a stop, `next`, `previous` or a `source` with nothing to play to: neither jack, no Bluetooth headset, no car ([q2playd: Headphones Required](../playd.md#headphones-required)). Nothing changes, and the service itself shows the owner "Connect headphones or Bluetooth to play" (Q2UI/1 `toast`), so a client does not toast it again. A `pause` always passes |
| `caps` | `caps play toggle pause resume next previous seek scan volume stop now watch source focus output rating rate like album click eq queue mode speed retry ab plays rated queue-list queue-move queue-remove queue-play queue-clear eq-state eq-mode eq-band eq-preamp eq-balance eq-3eq eq-reset eq-preset plays-min source-song play-paths play-folder` |

A card app's songs by their paths: one off the card's music is refused, its lines read; a head refused reads none; a song that is not there plays nothing:

```conformance
> Q2PLAY/1
< Q2PLAY/1 ok
> play paths 0 0 2 from=page:Downloads
> /mnt/mmc/Downloads/one.flac
> /mnt/mmc/Downloads/../.q2pod/ringnav-resume
< err play
> play paths 0 0 1 app=q2pod
< err play
> play paths 0 0 1
> /mnt/mmc/.other/song.flac
< err play
> play folder /mnt/mmc/Downloads/gone.flac order=name
< err play
```

<a id="path-words"></a>**Path words.** A path in `play paths` (each of its N lines) and `play folder` is one word with no space in it, the path percent-encoded as Q2LIB/1's `folder PATH` and `m3u PATH` are: `%XX` for a byte, either case of hex, so a space is `%20`, a `%` is `%25` and a non-ASCII name is its UTF-8 bytes (`/` and the letters, digits and `-._~` may stand as they are). It is decoded first, and every rule above is put to the decoded bytes, then to the file they resolve to: an encoded `..` (`%2e%2e`), an encoded slash (`%2F`, a slash like any), a dot folder or another app's (`%2eother`) are refused as the bytes they stand for. Refused with `err play` are a word with a space or control byte as it came, a `%` not followed by two hex digits (Q2LIB/1 would keep it as a `%`; a path is no place to guess) and a byte that decodes to a control one (`%00`, `%0A`). A card app's songs with a space, a percent sign and a non-ASCII name, then the refusals:

```conformance
> Q2PLAY/1
< Q2PLAY/1 ok
> play paths 0 0 2
> /mnt/mmc/Downloads/01%20-%20Title%20%5Bid%5D%20100%25.flac
> /mnt/mmc/Downloads/Bj%C3%B6rk%20%E2%80%93%20%C3%9Cn%C3%AF.flac
< ok
> play folder /mnt/mmc/Downloads/Bj%C3%B6rk%20%E2%80%93%20%C3%9Cn%C3%AF.flac order=name
< ok
> play paths 0 0 1
> /mnt/mmc/Downloads/%2e%2e/.other/song.flac
< err play
> play paths 0 0 1
> /mnt/mmc/Downloads/one.flac%00.mp3
< err play
> play paths 0 0 1
> /mnt/mmc/Downloads/one%zz.flac
< err play
> play folder /mnt/mmc/Downloads/one.flac%
< err play
```

The EQ page:

```conformance
> Q2PLAY/1
< Q2PLAY/1 ok
> eq state
< eq on=0 mode=off preamp=0 auto=1 balance=0 bands=10 name=
< band i=0 on=0 type=0 freq=31 gain=0 q=1.41
< band i=1 on=0 type=0 freq=63 gain=0 q=1.41
< band i=2 on=0 type=0 freq=125 gain=0 q=1.41
< band i=3 on=0 type=0 freq=250 gain=0 q=1.41
< band i=4 on=0 type=0 freq=500 gain=0 q=1.41
< band i=5 on=0 type=0 freq=1000 gain=0 q=1.41
< band i=6 on=0 type=0 freq=2000 gain=0 q=1.41
< band i=7 on=0 type=0 freq=4000 gain=0 q=1.41
< band i=8 on=0 type=0 freq=8000 gain=0 q=1.41
< band i=9 on=0 type=0 freq=16000 gain=0 q=1.41
< eq3 low=0 mid=0 high=0 preamp=0
< ok
> eq band 5 gain=3 freq=1200
< ok
> eq band 5 gain=3.25
< err eq band 5 gain=3.25
> eq preamp 1.5
< ok
> eq preamp 13
< err eq preamp 13
> eq balance -2
< ok
> eq mode peq
< ok
> eq
< eq on=1 mode=peq
> eq 3eq 2 0 -1.5
< ok
> eq
< eq on=1 mode=3eq
> eq mode off
< ok
> eq mode loud
< err eq mode loud
> eq reset
< ok
> eq preset list
< preset stock=Pop
< preset stock=Rock
< preset stock=Dance
< preset stock=Blues
< preset stock=Metal
< preset stock=Vocal
< preset stock=Classical
< preset stock=Jazz
< ok
> eq preset load stock=Rock
< eq loaded skipped=0 what=
> eq preset load card=Nothing
< err eq preset load card=Nothing
> eq preset save Mine
< err eq preset save Mine
> eq preset rename Mine Yours
< err eq preset rename Mine Yours
> eq preset delete Mine
< err eq preset delete Mine
```

The Ratings lists:

```conformance
> Q2PLAY/1
< Q2PLAY/1 ok
> rate 4 2
< ok
> rate 5 1
< ok
> rated stars=4-5
< rated id=1 stars=5 liked=0
< rated id=2 stars=4 liked=0
< ok
> like 1 2
< ok
> rated liked=1
< rated id=2 stars=4 liked=1
< ok
> rated albums
< ok
> rated stars=0-5
< err rated stars=0-5
```

Most Played, before anything was counted:

```conformance
> Q2PLAY/1
< Q2PLAY/1 ok
> plays
< ok
> plays count=101
< err plays count=101
> plays min 2
< ok
> plays min 0
< err plays min 0
```

Counted, a server song with no offline copy and its server down reads (the shape `test/playd.py` pins; a fresh stand-in Q2 has no counts to replay):

```text
played id=1073741826 plays=3 away=1
played id=1 plays=2
ok
```

## Ratings

A song's stars and its like are apart, as on today's Vamp ([q2playd: Ratings and likes](../playd.md#ratings-and-likes)): stars are set only by `rate`, five stars like nothing, and a like sets no stars. An album has hearts of its own, given only as a favourite (`album 5`) or taken (`album 0`), and its favourite is its songs' like ([Albums' hearts](../playd.md#albums-hearts)). Each change reaches the servers and the card's copy for a computer as one from the Q2's own pages does. Song ids are [the library's](library.md); an album is named by any of its songs (Q2LIB/1's `albums` gives one as `first`).

```conformance
> Q2PLAY/1
< Q2PLAY/1 ok
> play 0 0 2
> 1
> 2
< ok
> rating 0
< rating id=1 stars=0 liked=0
> rate 4 0
< ok
> like 1 0
< ok
> rating 1
< rating id=1 stars=4 liked=1
> like 1 1
< ok
> rate 3 2
< ok
> rating 2
< rating id=2 stars=3 liked=0
> like 0 1
< ok
> rate 0 1
< ok
> rating 0
< rating id=1 stars=0 liked=0
> rate 6 1
< err rate
> like 2 1
< err like
> rating 999
< err rating
> album 3 1
< err album
```

## Up Next

The queue from the song playing, as today's Up Next shows it and changes it ([q2playd: Up Next](../playd.md#up-next)). Places are in play order and move as the queue does: a client lists again before it acts on a place it listed a while ago.

```conformance
> Q2PLAY/1
< Q2PLAY/1 ok
> queue list 0 5
< queue at=0 total=0 next=0 wrap=0 from=
< ok
> play 0 0 3 from=album:First%20Light
> 1
> 2
> 3
< ok
> queue next 1
> 5
< ok
> queue last 1
> 6
< ok
> queue list 0 10
< queue at=0 total=5 next=2 wrap=0 from=album:First%20Light
< song pos=0 id=1
< song pos=1 id=5
< song pos=2 id=6
< song pos=3 id=2
< song pos=4 id=3
< ok
> queue move 1 0
< ok
> queue list 1 2
< queue at=0 total=5 next=2 wrap=0 from=album:First%20Light
< song pos=1 id=6
< song pos=2 id=5
< ok
> queue move 2 0
< err queue move 2 0
> queue remove 0
< err queue remove 0
> queue remove 4
< ok
> queue play 2
< ok
> queue list 0 10
< queue at=1 total=4 next=1 wrap=0 from=album:First%20Light
< song pos=0 id=1
< song pos=1 id=5
< song pos=2 id=6
< song pos=3 id=2
< ok
> queue clear
< ok
> queue list 0 10
< queue at=1 total=3 next=0 wrap=0 from=album:First%20Light
< song pos=0 id=1
< song pos=1 id=5
< song pos=2 id=2
< ok
> mode 0 2
< ok
> queue list 2 5
< queue at=1 total=3 next=0 wrap=1 from=album:First%20Light
< song pos=2 id=2
< song pos=0 id=1 again=1
< song pos=1 id=5 again=1
< ok
> mode 0 0
< ok
> queue list 0 501
< err queue list 0 501
```

## Audio focus

What plays is the queue's or one source's. A `source` takes the player for its connection, the **holder**: the song playing is cut, and the queue is put aside as it is (its songs, its place, the position). While the source plays, `pause`, `resume`, `toggle`, `seek`, `volume` and `stop` act on it and `next` and `previous` are refused; `now` shows its fields (no title: the URL's last part) with `id=0`. Another `source` from the holder moves it to that URL.

The holder is told, by a line between answers, when it loses the player for any reason but its own `focus release`: `focus lost why=W`, W `end` (the URL played out), `error` (it did not open, or the player went away), `stop` (a `stop` from anyone) or `taken` (a `play` from anyone, or another connection's `source`). On `end`, `error` and `focus release`, and when the holder's connection closes, the queue comes back **paused** where it was put aside (stopped, if it was), and `resume` plays it from there: it never starts again on its own. On `stop` it comes back stopped at its song; on `taken` by a `play` it is dropped, and by another connection's `source` it stays put aside for that one.

**`now`** is `now` and these fields, in this order: `title`, `artist`, `album` (free text, percent-encoded), `state` (0 stopped, 1 playing, 2 paused), `pos` (seconds), `len` (seconds, 0 until the player knows), `volume`, `id` (the song's library id, 0 for a song played from an app's list of paths), `shuffle` (1 while the queue plays shuffled), `repeat` (0 Off, 1 One, 2 All), `wait` (1 while the queue waits for an app's song not there yet, [q2playd: The answer as it grows](../playd.md#the-answer-as-it-grows)), `down` (1 while the app of the list playing says its server is down), `ab_a` and `ab_b` (A-B Repeat's points in seconds, -1 for one not set), `source` (what holds the player in the queue's place: `url` a source's URL, `pcm` a PCM source such as `q2tuner`'s radio, `song` a game's clip of a library song (`source song`), empty while the queue plays or nothing does), and Now Playing's loading row (today's `patch/np_stream.c`: "7.0 of 20 MB", "Server error 502"): `have` and `total`, the bytes of an app's song there and its whole size, by the app's `.stream` line, while the queue waits for it (`wait=1`) or while `q2player` waits at the bytes the song playing has, else 0 and 0 (a total of 0 with `have` above it: not known), and `reason`, why the list's app cannot reach its server, `http-N` (its HTTP status), `no-answer`, `not-found` (its name does not resolve) or `unreachable`, empty while it can ([q2playd: A song played while it arrives](../playd.md#a-song-played-while-it-arrives)). Last, `speaker`: the AirPlay speaker playing what the Q2 plays, by the name the AirPlay app gives it, empty with none or an unnamed one; Now Playing More's AirPlay row reads "AirPlay: `speaker`" then, else "AirPlay", as today's (`patch/airplay.c` `airplay_more`, [q2playd: AirPlay](../playd.md#airplay)). A held Next or Previous scans only with `source` empty and a song playing or paused, as today's `patch/seek.c` `seek_allowed` lets only a local song scan; otherwise it skips (`next`, `previous`; refused under a source too). Now Playing shows Retry and Skip once a song has waited 10 s with `down` 1, as today's Vamp does (`patch/np_stream.c`). A client reads the fields by name: more may follow. Song ids are [the library's](library.md): a card song's from `songtable`, a server song's from `servertable` (ids from `0x40000000`), which plays through its app ([q2playd: Server songs](../playd.md#server-songs)).

```conformance
> Q2PLAY/1
< Q2PLAY/1 ok
> caps
< caps play toggle pause resume next previous seek scan volume stop now watch source focus output rating rate like album click eq queue mode speed retry ab plays rated queue-list queue-move queue-remove queue-play queue-clear eq-state eq-mode eq-band eq-preamp eq-balance eq-3eq eq-reset eq-preset plays-min source-song play-paths play-folder
> now
< ~ now title= artist= album= state=0 pos=0 len=0 volume=\d+ id=0 shuffle=\d repeat=\d wait=0 down=0 ab_a=-1 ab_b=-1 source= have=0 total=0 reason= speaker=
> retry
< err retry
> play 1 0 3
> 1
> 2
> 3
< ok
> now
< ~ now title=Beta artist=Bob album=First state=1 pos=0 len=0 volume=\d+ id=2 shuffle=\d repeat=\d wait=\d down=\d ab_a=-1 ab_b=-1 source= have=0 total=0 reason= speaker=
> pause
< ok
> toggle
< ok
> resume
< ok
> next
< ok
> previous
< ok
> queue next 1
> 3
< ok
> queue last 1
> 1
< ok
> queue drop 9
< err queue drop 9
> mode -1 2
< ok
> mode -1 0
< ok
> seek 0
< ok
> scan 1
< ok
> scan 0
< ok
> scan 2
< err scan 2
> volume 30
< ok
> volume 101
< err volume 101
> click wheel
< ok
> eq off
< ok
> eq
< eq on=0 mode=off
> speed
< ~ speed mode=0 folder=\d
> speed 2
< ok
> speed
< ~ speed mode=2 folder=\d
> speed 0
< ok
> speed 4
< err speed 4
> ab b
< err ab b
> ab a 1
< ok
> ab b 3
< ok
> now
< ~ now title=\S* artist=\S* album=\S* state=\d pos=\d+ len=\d+ volume=\d+ id=\d+ shuffle=\d repeat=\d wait=\d down=\d ab_a=1 ab_b=3 source= have=0 total=0 reason= speaker=
> ab off
< ok
> output
< output dac
> output bluetooth
< ok
> output
< output bluetooth
> output dac
< ok
> watch
< ok
> stop
<* ~ now .*
< ok
< ~ now title=\S* artist=\S* album=\S* state=0 pos=\d+ len=\d+ volume=30 id=\d+ shuffle=\d repeat=\d wait=\d down=\d ab_a=-1 ab_b=-1 source= have=0 total=0 reason= speaker=
> bogus
< err bogus
```

```conformance
> Q2PLAY/2
< err version
```

A renderer plays a URL from a phone and gives the queue back (`=` in the URL encoded as `%3D`):

```conformance
> Q2PLAY/1
< Q2PLAY/1 ok
> play 0 0 2
> 1
> 2
< ok
> source http://192.168.1.20:8200/MediaItems/22.mp3?q%3D1 title=Delta artist=Dee album=Phone
< ok
> now
< ~ now title=Delta artist=Dee album=Phone state=1 pos=0 len=0 volume=\d+ id=0 shuffle=\d repeat=\d wait=\d down=\d ab_a=-1 ab_b=-1 source=url have=0 total=0 reason= speaker=
> focus
< focus source=1 held=1
> next
< err next
> source ftp://192.168.1.20/22.mp3
< err source
> focus release
< ok
> now
< ~ now title=Alpha artist=Ann album=First state=2 pos=0 len=0 volume=\d+ id=1 shuffle=\d repeat=\d wait=\d down=\d ab_a=-1 ab_b=-1 source= have=0 total=0 reason= speaker=
> focus release
< err focus release
```

A game plays a clip of the library's song 2 from 30 s in, the answer not shown, then gives the queue back (Caller Ten, [q2playd: A song's clip](../playd.md#a-songs-clip)):

```conformance
> Q2PLAY/1
< Q2PLAY/1 ok
> play 0 0 2
> 1
> 2
< ok
> source song 2 at=30
< ok
> now
< ~ now title= artist= album= state=1 pos=30 len=0 volume=\d+ id=0 shuffle=\d repeat=\d wait=\d down=\d ab_a=-1 ab_b=-1 source=song have=0 total=0 reason= speaker=
> source song 99
< err source
> focus release
< ok
> now
< ~ now title=Alpha artist=Ann album=First state=2 pos=0 len=0 volume=\d+ id=1 shuffle=\d repeat=\d wait=\d down=\d ab_a=-1 ab_b=-1 source= have=0 total=0 reason= speaker=
```

A stop from anyone ends the source; its holder is told:

```conformance
> Q2PLAY/1
< Q2PLAY/1 ok
> source http://192.168.1.20:8200/MediaItems/23.flac
< ok
> stop
< focus lost why=stop
< ok
> focus
< focus source=0 held=0
```
