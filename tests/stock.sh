#!/bin/sh
# tests/stock.sh: prints a copy of the MP 1.1 install made of symlinks, without the pk3s that
# servers download into main/ (the original loads every pk3 there, so a downloaded one can replace
# weapon files, menus and cvars). Keeps the stock paks, the localized ones and ours (zzzzz_cod1_*).
# Tests run there, so they neither depend on nor write into the user's install.
SRC=${LIBCOD1_MP11:-$HOME/Downloads/Call of Duty - R}
[ -d "$SRC" ] || exit 1
DST=$(cd "$(dirname "$0")/.." && pwd)/build/mp11-stock
mkdir -p "$DST/main"
rm -f "$DST/servercache.dat"
for f in "$SRC"/*; do
	case ${f##*/} in [Mm]ain | servercache.dat) ;; *) ln -sfn "$f" "$DST/${f##*/}" ;; esac # the browser's lists: profile state
done
find "$DST/main" -maxdepth 1 -type l -delete
for f in "$SRC"/[Mm]ain/*; do
	case ${f##*/} in
	*.pk3 | *.PK3)
		case ${f##*/} in [Pp]ak[0-9]*.pk3 | localized_*.pk3 | zzzzz_cod1_*.pk3) ;; *) continue ;; esac ;;
	config_mp.cfg | autoexec_mp.cfg | hunkusage.dat) continue ;; # profile state, not install
	esac
	ln -sfn "$f" "$DST/main/${f##*/}"
done
echo "$DST"
