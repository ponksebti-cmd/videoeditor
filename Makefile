# =============================================================================
# LUMEN Video Editor — C++17 engine + LuaJIT 2.1 + FFmpeg 7.1
# =============================================================================
ROOT      := $(abspath .)
THIRD     := $(ROOT)/third_party
LUAJIT    := $(THIRD)/luajit
FFMPEG    := $(THIRD)/ffmpeg-install

CXX       ?= g++
CXXFLAGS  := -std=c++17 -O2 -g -Wall -Wextra -Wno-unused-parameter -fPIC \
             -I$(ROOT)/engine/include -I$(LUAJIT)/src -I$(FFMPEG)/include
LDFLAGS   := -L$(FFMPEG)/lib -Wl,-rpath,$(FFMPEG)/lib
LIBS      := $(LUAJIT)/src/libluajit.a -lavformat -lavcodec -lavutil -lswscale -lswresample \
             -ldl -lpthread -lm

TARGET    := $(ROOT)/bin/lumen-editor
SRCS      := $(wildcard engine/src/*.cpp)
OBJS      := $(patsubst engine/src/%.cpp,$(ROOT)/bin/obj/%.o,$(SRCS))
DEPS      := $(OBJS:.o=.d)

.PHONY: all deps clean run test

all: deps $(TARGET)

# ---- Fetch & build vendored LuaJIT + FFmpeg (only if missing) ----------------
deps: $(LUAJIT)/src/libluajit.a $(FFMPEG)/lib/libavcodec.so

$(LUAJIT)/src/libluajit.a:
	@echo "[deps] building LuaJIT 2.1"
	@mkdir -p $(THIRD)
	@if [ ! -d $(LUAJIT) ]; then \
	  curl -fsSL https://codeload.github.com/LuaJIT/LuaJIT/tar.gz/refs/heads/v2.1 -o $(THIRD)/luajit.tar.gz && \
	  tar xzf $(THIRD)/luajit.tar.gz -C $(THIRD) && mv $(THIRD)/LuaJIT-2.1 $(LUAJIT); \
	fi
	@$(MAKE) -C $(LUAJIT) -j2 XCFLAGS="-fPIC" >/dev/null

$(FFMPEG)/lib/libavcodec.so:
	@echo "[deps] building FFmpeg 7.1 (minimal codec/muxer profile)"
	@mkdir -p $(THIRD)
	@if [ ! -d $(THIRD)/ffmpeg ]; then \
	  curl -fsSL https://codeload.github.com/FFmpeg/FFmpeg/tar.gz/refs/tags/n7.1 -o $(THIRD)/ffmpeg.tar.gz && \
	  tar xzf $(THIRD)/ffmpeg.tar.gz -C $(THIRD) && mv $(THIRD)/FFmpeg-n7.1 $(THIRD)/ffmpeg; \
	fi
	@cd $(THIRD)/ffmpeg && ./configure \
	  --prefix=$(FFMPEG) --disable-everything --disable-doc --disable-programs \
	  --disable-network --disable-autodetect --disable-asm \
	  --enable-shared --enable-pic \
	  --enable-avformat --enable-avcodec --enable-avutil --enable-swscale --enable-swresample \
	  --enable-decoder=h264,mpeg4,mjpeg,png,rawvideo,aac,pcm_s16le,pcm_f32le,mp3,vp8,vp9 \
	  --enable-encoder=mpeg4,mjpeg,png,rawvideo,aac,pcm_s16le \
	  --enable-demuxer=mov,matroska,image2,wav,mp3,ogg \
	  --enable-muxer=mp4,matroska,image2,wav,null \
	  --enable-parser=h264,mpeg4,aac,mjpeg,png \
	  --enable-protocol=file,pipe \
	  --enable-filter=scale,format >/dev/null && \
	  $(MAKE) -j2 >/dev/null && $(MAKE) install >/dev/null

# ---- Engine -----------------------------------------------------------------
$(ROOT)/bin/obj/%.o: engine/src/%.cpp
	@mkdir -p $(dir $@)
	@echo "[c++] $@"
	@$(CXX) $(CXXFLAGS) -MMD -MP -c $< -o $@

$(TARGET): $(OBJS)
	@mkdir -p $(dir $@)
	@echo "[link] $@"
	@$(CXX) $(OBJS) $(LDFLAGS) $(LIBS) -o $@

run: all
	@$(TARGET) --port 8080

test: all
	@bash tests/run.sh

clean:
	rm -rf $(ROOT)/bin

-include $(DEPS)
