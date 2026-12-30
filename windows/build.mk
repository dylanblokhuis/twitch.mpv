# Invoked from the project root after the pinned dependency step.
ifeq (,$(filter MINGW% MSYS% UCRT% CLANG%,$(shell uname -s)))
CROSS ?= x86_64-w64-mingw32-
endif

CC := $(CROSS)gcc
CXX := $(CROSS)g++
RC := $(CROSS)windres
BIN := build/win
OBJ := $(BIN)/obj
MPV := build/win-mpv
CFLAGS := @$(MPV)/compile.rsp -std=gnu17 -Wall -Wextra -Wformat=2 -MMD -MP -Isrc -Iwindows -Ivendor/cjson
LIBS := @$(MPV)/link.rsp -lcomctl32 -lgdiplus -lmsimg32 -lwindowscodecs -lwinhttp -lole32 -luuid -lshlwapi
SOURCES := app layout session ui transcript display vo_twitch chat emotes emote_decode stream http resolve_async player cJSON
OBJECTS := $(addprefix $(OBJ)/,$(addsuffix .o,$(SOURCES)))
TESTS := $(addprefix $(BIN)/,stream-tests.exe chat-tests.exe emote-tests.exe app-tests.exe launch-tests.exe)
vpath %.c windows src vendor/cjson

.PHONY: player tests compile-commands
.DELETE_ON_ERROR:
player: $(BIN)/twitch.mpv.exe
tests: player $(TESTS)

compile-commands:
	python3 scripts/compile-commands.py "$(CC)" $(CFLAGS)

$(OBJ):
	mkdir -p $@

$(OBJ)/resource.o: windows/app.rc windows/app.manifest assets/twitch.ico | $(OBJ)
	$(RC) -I. $< -O coff -o $@

# The VO includes mpv-internal inline functions. Silence warnings in those headers.
$(OBJ)/vo_twitch.o: CFLAGS += -Wno-unused-parameter -Wno-cast-function-type
$(OBJ)/%.o: %.c $(MPV)/compile.rsp windows/build.mk | $(OBJ)
	$(CC) $(CFLAGS) -c $< -o $@

$(BIN)/twitch.mpv.exe: $(OBJECTS) $(OBJ)/resource.o $(MPV)/link.rsp $(MPV)/libmpv.a
	$(CXX) $(filter %.o,$^) $(LIBS) -mwindows -municode -o $@
	@$(CROSS)objdump -p $@ > $(OBJ)/imports.txt
	@if grep -iE 'DLL Name: (lib.*|zlib1|mpv.*)\.dll' $(OBJ)/imports.txt; then \
	    echo 'Unexpected external DLL dependency' >&2; exit 1; fi

$(OBJ)/test-%.o: tests/windows/%.c $(MPV)/compile.rsp windows/build.mk | $(OBJ)
	$(CC) $(CFLAGS) -c $< -o $@

$(BIN)/stream-tests.exe: $(OBJ)/test-stream.o $(OBJ)/http.o $(OBJ)/cJSON.o
	$(CC) -static -s $^ -lwinhttp -o $@

$(BIN)/chat-tests.exe: $(OBJ)/test-chat.o
	$(CC) -static -s $^ -lwinhttp -lws2_32 -lcrypt32 -ladvapi32 -o $@

$(BIN)/launch-tests.exe: $(OBJ)/test-launch.o | $(BIN)/twitch.mpv.exe
	$(CC) -static -s -municode $^ -luser32 -o $@

$(BIN)/emote-tests.exe: $(OBJ)/test-emotes.o $(OBJ)/emote_decode.o $(OBJ)/http.o $(OBJ)/cJSON.o
	$(CC) -static -s $^ -Lbuild/win-deps/lib -lwebpdemux -lwebp -lsharpyuv -lwindowscodecs -lole32 -luuid -lwinhttp -o $@

$(BIN)/app-tests.exe: $(filter-out $(OBJ)/app.o $(OBJ)/transcript.o,$(OBJECTS)) $(OBJ)/resource.o \
                      $(OBJ)/test-app.o $(OBJ)/test-panel.o $(MPV)/link.rsp $(MPV)/libmpv.a
	$(CXX) $(filter %.o,$^) $(LIBS) -Wl,--wrap=tw_resolve_playback,--wrap=tw_display_present,--wrap=tw_display_lost -o $@

-include $(wildcard $(OBJ)/*.d)
