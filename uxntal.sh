#!/bin/bash
if [ -z "$UXNDIR" -o $# -ne 2 ];
then
  echo "usage: uxntal.sh <src> <rom>"
  echo " NOTE: set UXNDIR to UxnFenster"
  exit 1
fi
SRC=$1
ROM=$2
exec $UXNDIR/uxn-fenster $UXNDIR/uxntal/drifblim.rom "$SRC" "$ROM"
