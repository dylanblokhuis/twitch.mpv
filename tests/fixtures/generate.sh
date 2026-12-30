#!/bin/sh
# Regenerate the offline playback fixture. Static bars with two changing
# patches expose a frozen renderer. A silent track exercises the audio clock.
set -eu
cd "$(dirname "$0")"
ffmpeg -loglevel error -nostdin -y -f lavfi -i smptebars=size=1280x720:rate=30 \
  -f lavfi -i anullsrc=sample_rate=48000:channel_layout=stereo -t 10 \
  -vf "drawbox=x=330:y=250:w=160:h=160:color=black:t=fill:enable='lt(mod(t,1),.5)',drawbox=x=790:y=250:w=160:h=160:color=white:t=fill:enable='gte(mod(t,1),.5)'" \
  -c:v libx264 -threads 3 -crf 26 -preset fast -pix_fmt yuv420p -g 60 -c:a aac -movflags +faststart bars.mp4
# Non-macroblock-aligned width exercises the visible crop on decoder surfaces.
ffmpeg -loglevel error -nostdin -y -i bars.mp4 -vf scale=852:480,setsar=1 \
  -c:v libx264 -threads 3 -crf 26 -preset fast -pix_fmt yuv420p -g 60 -c:a copy -movflags +faststart low.mp4
