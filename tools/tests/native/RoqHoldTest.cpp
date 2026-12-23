// Copyright (C) 2026 openQ4 contributors. GPL-3.0-or-later.
// Exercise native RoQ packet handling and presentation without a renderer.
#include <cassert>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>

using byte = unsigned char;
enum { FMV_IDLE, FMV_PLAY, FMV_LOOPED, FMV_EOF, FS_SEEK_SET };
struct cinData_t {
    int imageWidth, imageHeight, status;
    byte *image;
    unsigned frameSerial;
};
struct File {
    std::ifstream stream;
    int Read(byte *out, int count) {
        stream.read(reinterpret_cast<char *>(out), count);
        return static_cast<int>(stream.gcount());
    }
    int Seek(int offset, int) {
        stream.clear();
        return stream.seekg(offset) ? 0 : -1;
    }
};
struct FileSystem {
    File *OpenFileRead(const char *path) {
        auto *file = new File{std::ifstream(path, std::ios::binary)};
        assert(file->stream);
        return file;
    }
    void CloseFile(File *file) { delete file; }
} files, *fileSystem = &files;
struct Common { void DPrintf(const char *) {} } console, *common = &console;
static unsigned cinematicFrameSerial;
static byte file[65536 + 8];

// @ROQ_CONSTANTS@
struct idCinematicLocal {
    const char *fileName;
    File *iFile = nullptr;
    int ROQSize, RoQPlayed = 0, roqFPS = 0, roq_flags = 0, roqF0 = 0, roqF1 = 0;
    unsigned roq_id = 0, RoQFrameSize = 0, lastDecodeSerial = 0;
    int startTime = 0, frameRate = 30, tfps = 0, numQuads = -1, status = FMV_IDLE;
    bool inMemory = false, dirty = false, looping = false;
    bool holdAtEnd = true, heldFrame = false, reachedStreamEnd = false;
    // The fixtures contain skip-only VQ frames. Keep two distinct output buffers.
    int CIN_WIDTH = 16, CIN_HEIGHT = 16, samplesPerLine = 64, ysize = 16, screenDelta = 1024;
    int normalBuffer0 = 0, t[2]{}, qStatus[2]{};
    byte pixels[2048]{}, *image = pixels, *buf = nullptr;
    bool readQuadInfo(byte *data) { return data[0] == 16 && data[2] == 16; }
    void setupQuad(int, int) {}
    void RoQPrepMcomp(int, int) {}
    void blitVQQuad32fs(int, byte *begin, byte *end) { assert(end - begin == 2); }
    void decodeCodeBook(byte *, unsigned short, unsigned) { assert(false); }
    void JPEGBlit(byte *, byte *, unsigned) { assert(false); }
    void RoQ_init();
    void RoQInterrupt();
    void RoQShutdown();
    void RoQReset();
    void ResetTime(int);
    cinData_t ImageForTime(int);
};

// @ROQ_METHODS@

int main(int argc, char **argv) {
    assert(argc == 3);
    idCinematicLocal video{};
    video.fileName = argv[1];
    video.ROQSize = static_cast<int>(std::ifstream(argv[1], std::ios::binary | std::ios::ate).tellg());
    video.RoQReset();
    video.ResetTime(0);
    const auto first = video.ImageForTime(0);
    const auto last = video.ImageForTime(600);
    const auto repeated = video.ImageForTime(1600);
    const bool truncated = std::string(argv[2]) == "short";
    assert(first.image && last.frameSerial - first.frameSerial == (truncated ? 10u : 11u));
    if (truncated) {
        assert(!repeated.image);
    } else {
        assert(last.image && repeated.image == last.image && repeated.frameSerial == last.frameSerial);
        video.ResetTime(0);
        const auto restarted = video.ImageForTime(0);
        assert(restarted.image && restarted.frameSerial > last.frameSerial);
    }
    video.RoQShutdown();
    std::printf("RoQ %s passed\n", argv[2]);
}
