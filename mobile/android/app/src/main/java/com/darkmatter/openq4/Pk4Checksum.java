// SPDX-License-Identifier: GPL-3.0-or-later
package com.darkmatter.openq4;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.io.InterruptedIOException;
import java.io.RandomAccessFile;
import java.nio.ByteBuffer;
import java.nio.channels.FileChannel;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Enumeration;
import java.util.HashSet;
import java.util.List;
import java.util.Locale;
import java.util.Set;
import java.util.zip.CRC32;
import java.util.zip.DataFormatException;
import java.util.zip.Inflater;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;

/** Read-only retail PK4 validation without SDL/native library initialization. */
final class Pk4Checksum {
    private static final int MAX_ENTRIES = 65535;
    private static final int MAX_DIRECTORY_BYTES = 16 * 1024 * 1024;
    private static final long MAX_EXPANDED_BYTES = 8L * 1024 * 1024 * 1024;

    enum Problem { INVALID_ARCHIVE, LIMIT, CORRUPT_ENTRY, CHANGED_FILE }

    static final class Invalid extends IOException {
        final Problem problem;
        final String entry;
        Invalid(Problem problem, String entry) {
            super("PK4 " + problem + ": " + entry);
            this.problem = problem;
            this.entry = entry;
        }
    }

    interface Progress {
        /** False cancels the read. A zero total means central-directory inspection. */
        boolean update(long verifiedBytes, long totalBytes) throws IOException;
    }

    static final class Result {
        final int checksum;
        final long expandedBytes;
        final boolean payloadVerified;
        Result(int checksum, long expandedBytes, boolean payloadVerified) {
            this.checksum = checksum;
            this.expandedBytes = expandedBytes;
            this.payloadVerified = payloadVerified;
        }
    }

    private static void progress(Progress progress, long verified, long total) throws IOException {
        if (Thread.currentThread().isInterrupted() || (progress != null && !progress.update(verified, total))) {
            throw new InterruptedIOException("PK4 verification cancelled");
        }
    }

    private static int little16(byte[] bytes, int offset) {
        return (bytes[offset] & 255) | ((bytes[offset+1] & 255) << 8);
    }

    private static long little32(byte[] bytes, int offset) {
        return little16(bytes, offset) | ((long)little16(bytes, offset+2) << 16);
    }

    /** Bound classic ZIP metadata before ZipFile allocates its directory index. */
    private static int inspectDirectory(File file, long length) throws IOException {
        byte[] tail = new byte[(int)Math.min(length, 65535 + 22 + 20)];
        try (RandomAccessFile input = new RandomAccessFile(file, "r")) {
            input.seek(length - tail.length);
            input.readFully(tail);
        }
        for (int at = tail.length - 22; at >= 0; --at) {
            if (little32(tail, at) != 0x06054b50L || at + 22 + little16(tail, at+20) != tail.length) continue;
            int count = little16(tail, at+10);
            long size = little32(tail, at+12), offset = little32(tail, at+16);
            // The required retail baseline uses classic, single-disk ZIPs.
            // A ZIP64 locator could supersede the bounded classic metadata.
            if (count == 65535 || size > MAX_DIRECTORY_BYTES || offset == 0xffffffffL ||
                    (at >= 20 && little32(tail, at-20) == 0x07064b50L)) {
                throw new Invalid(Problem.LIMIT, file.getName());
            }
            if (little16(tail, at+4) != 0 || little16(tail, at+6) != 0 ||
                    little16(tail, at+8) != count || size < (long)count * 46 ||
                    offset + size > length - tail.length + at) {
                throw new Invalid(Problem.INVALID_ARCHIVE, file.getName());
            }
            return count;
        }
        throw new Invalid(Problem.INVALID_ARCHIVE, file.getName());
    }

    private static void readFully(FileChannel channel, long position, byte[] dest, int offset, int length, String name) throws IOException {
        int done = 0;
        while (done < length) {
            int n = channel.read(ByteBuffer.wrap(dest, offset + done, length - done), position + done);
            if (n < 0) throw new Invalid(Problem.INVALID_ARCHIVE, name);
            if (n == 0) throw new Invalid(Problem.CORRUPT_ENTRY, name);
            done += n;
        }
    }

    private static final class ChannelEntry {
        final String name;
        final int method;
        final long crc;
        final long compressedSize;
        final long uncompressedSize;
        final long localHeaderOffset;

        ChannelEntry(String name, int method, long crc, long compressedSize, long uncompressedSize, long localHeaderOffset) {
            this.name = name;
            this.method = method;
            this.crc = crc;
            this.compressedSize = compressedSize;
            this.uncompressedSize = uncompressedSize;
            this.localHeaderOffset = localHeaderOffset;
        }
    }

    /**
     * Read and verify a retail PK4 directly from a seekable FileChannel slice
     * [startOffset, startOffset + length), matching read(File, ...) limits and
     * MD4 checksum calculation without requiring a filesystem path.
     */
    static Result read(FileChannel channel, String displayName, long startOffset, long length,
                       boolean verifyPayload, Progress progress) throws IOException {
        progress(progress, 0, 0);
        String archiveName = displayName == null ? "" : displayName;
        if (channel == null || startOffset < 0 || length < 22) {
            throw new Invalid(Problem.INVALID_ARCHIVE, archiveName);
        }
        if (length > Integer.MAX_VALUE) {
            throw new Invalid(Problem.LIMIT, archiveName);
        }
        long channelSize = channel.size();
        if (startOffset > channelSize || length > channelSize - startOffset) {
            throw new Invalid(Problem.INVALID_ARCHIVE, archiveName);
        }

        int tailLen = (int)Math.min(length, 65535 + 22 + 20);
        byte[] tail = new byte[tailLen];
        readFully(channel, startOffset + length - tailLen, tail, 0, tailLen, archiveName);
        int entryCount = -1;
        long cdSize = 0;
        long cdOffset = 0;
        for (int at = tail.length - 22; at >= 0; --at) {
            if (little32(tail, at) != 0x06054b50L || at + 22 + little16(tail, at + 20) != tail.length) continue;
            int count = little16(tail, at + 10);
            long size = little32(tail, at + 12), offset = little32(tail, at + 16);
            if (count == 65535 || size > MAX_DIRECTORY_BYTES || offset == 0xffffffffL ||
                    (at >= 20 && little32(tail, at - 20) == 0x07064b50L)) {
                throw new Invalid(Problem.LIMIT, archiveName);
            }
            if (little16(tail, at + 4) != 0 || little16(tail, at + 6) != 0 ||
                    little16(tail, at + 8) != count || size < (long)count * 46 ||
                    offset + size > length - tail.length + at) {
                throw new Invalid(Problem.INVALID_ARCHIVE, archiveName);
            }
            entryCount = count;
            cdSize = size;
            cdOffset = offset;
            break;
        }
        if (entryCount < 0) {
            throw new Invalid(Problem.INVALID_ARCHIVE, archiveName);
        }

        byte[] cd = new byte[(int)cdSize];
        readFully(channel, startOffset + cdOffset, cd, 0, cd.length, archiveName);
        ByteArrayOutputStream crcs = new ByteArrayOutputStream();
        List<ChannelEntry> entries = new ArrayList<>(entryCount);
        Set<String> names = new HashSet<>();
        long total = 0;
        int cursor = 0;
        for (int index = 0; index < entryCount; ++index) {
            progress(progress, 0, 0);
            if (entries.size() >= MAX_ENTRIES) throw new Invalid(Problem.LIMIT, archiveName);
            if (cursor + 46 > cd.length || little32(cd, cursor) != 0x02014b50L) {
                throw new Invalid(Problem.INVALID_ARCHIVE, archiveName);
            }
            int flags = little16(cd, cursor + 8);
            int method = little16(cd, cursor + 10);
            long crc = little32(cd, cursor + 16);
            long compSize = little32(cd, cursor + 20);
            long uncompSize = little32(cd, cursor + 24);
            int nameLen = little16(cd, cursor + 28);
            int extraLen = little16(cd, cursor + 30);
            int commentLen = little16(cd, cursor + 32);
            int diskStart = little16(cd, cursor + 34);
            long localOffset = little32(cd, cursor + 42);
            int recordSize = 46 + nameLen + extraLen + commentLen;
            if (cursor + recordSize > cd.length || diskStart != 0 || (flags & 1) != 0) {
                throw new Invalid(Problem.INVALID_ARCHIVE, archiveName);
            }
            if (nameLen > 4096) throw new Invalid(Problem.INVALID_ARCHIVE, archiveName);
            String name = new String(cd, cursor + 46, nameLen, StandardCharsets.UTF_8);
            if (!names.add(name.replace('\\', '/').toLowerCase(Locale.ROOT))) {
                throw new Invalid(Problem.INVALID_ARCHIVE, name);
            }
            if (uncompSize > Integer.MAX_VALUE || uncompSize > MAX_EXPANDED_BYTES - total ||
                    compSize > length || localOffset >= length) {
                throw new Invalid(Problem.LIMIT, name);
            }
            if (method != ZipEntry.STORED && method != ZipEntry.DEFLATED) {
                throw new Invalid(Problem.INVALID_ARCHIVE, name);
            }
            if (method == ZipEntry.STORED && compSize != uncompSize) {
                throw new Invalid(Problem.INVALID_ARCHIVE, name);
            }
            total += uncompSize;
            entries.add(new ChannelEntry(name, method, crc, compSize, uncompSize, localOffset));
            if (uncompSize > 0) {
                for (int shift = 0; shift < 32; shift += 8) crcs.write((int)(crc >>> shift) & 255);
            }
            cursor += recordSize;
        }
        if (cursor != cd.length) {
            throw new Invalid(Problem.INVALID_ARCHIVE, archiveName);
        }

        if (verifyPayload) {
            byte[] header = new byte[30];
            byte[] inBuf = new byte[64 * 1024];
            byte[] outBuf = new byte[64 * 1024];
            long verified = 0;
            progress(progress, 0, total);
            for (ChannelEntry entry : entries) {
                if (entry.localHeaderOffset + 30 > length) {
                    throw new Invalid(Problem.INVALID_ARCHIVE, entry.name);
                }
                readFully(channel, startOffset + entry.localHeaderOffset, header, 0, 30, entry.name);
                if (little32(header, 0) != 0x04034b50L) {
                    throw new Invalid(Problem.INVALID_ARCHIVE, entry.name);
                }
                int localMethod = little16(header, 8);
                int localNameLen = little16(header, 26);
                int localExtraLen = little16(header, 28);
                long dataOffset = entry.localHeaderOffset + 30L + localNameLen + localExtraLen;
                if (localMethod != entry.method || dataOffset > length || entry.compressedSize > length - dataOffset) {
                    throw new Invalid(Problem.INVALID_ARCHIVE, entry.name);
                }

                CRC32 actual = new CRC32();
                long produced = 0;
                long remaining = entry.compressedSize;
                long pos = startOffset + dataOffset;
                if (entry.method == ZipEntry.STORED) {
                    while (remaining > 0) {
                        int want = (int)Math.min(inBuf.length, remaining);
                        readFully(channel, pos, inBuf, 0, want, entry.name);
                        pos += want;
                        remaining -= want;
                        actual.update(inBuf, 0, want);
                        produced += want;
                        verified += want;
                        progress(progress, verified, total);
                    }
                } else {
                    Inflater inflater = new Inflater(true);
                    try {
                        while (!inflater.finished()) {
                            if (inflater.needsInput()) {
                                if (remaining <= 0) throw new Invalid(Problem.CORRUPT_ENTRY, entry.name);
                                int want = (int)Math.min(inBuf.length, remaining);
                                readFully(channel, pos, inBuf, 0, want, entry.name);
                                pos += want;
                                remaining -= want;
                                inflater.setInput(inBuf, 0, want);
                            }
                            int outCount = inflater.inflate(outBuf);
                            if (outCount > 0) {
                                if (outCount > entry.uncompressedSize - produced) {
                                    throw new Invalid(Problem.CORRUPT_ENTRY, entry.name);
                                }
                                actual.update(outBuf, 0, outCount);
                                produced += outCount;
                                verified += outCount;
                                progress(progress, verified, total);
                            } else if (inflater.needsDictionary()) {
                                throw new Invalid(Problem.CORRUPT_ENTRY, entry.name);
                            } else if (!inflater.finished() && !inflater.needsInput()) {
                                throw new Invalid(Problem.CORRUPT_ENTRY, entry.name);
                            }
                        }
                    } catch (DataFormatException error) {
                        throw new Invalid(Problem.CORRUPT_ENTRY, entry.name);
                    } finally {
                        inflater.end();
                    }
                }
                if (produced != entry.uncompressedSize || actual.getValue() != entry.crc) {
                    throw new Invalid(Problem.CORRUPT_ENTRY, entry.name);
                }
            }
            progress(progress, verified, total);
        }

        if (channel.size() != channelSize) {
            throw new Invalid(Problem.CHANGED_FILE, archiveName);
        }
        return new Result(blockChecksum(crcs.toByteArray()), total, verifyPayload);
    }

    /**
     * Fold the CRCs of nonempty entries in central-directory order, exactly as
     * FileSystem.cpp does. Full verification also checks each entry's actual
     * uncompressed bytes; the compatibility checksum alone only covers metadata.
     */
    static Result read(File file, boolean verifyPayload, Progress progress) throws IOException {
        progress(progress, 0, 0);
        File canonical = file.getCanonicalFile();
        long length = canonical.length();
        long modified = canonical.lastModified();
        if (!canonical.isFile() || length < 22) throw new Invalid(Problem.INVALID_ARCHIVE, file.getName());
        if (length > Integer.MAX_VALUE) throw new Invalid(Problem.LIMIT, file.getName());
        int entryCount = inspectDirectory(canonical, length);
        ByteArrayOutputStream crcs = new ByteArrayOutputStream();
        long total = 0;
        try (ZipFile zip = new ZipFile(canonical)) {
            if (zip.size() != entryCount) throw new Invalid(Problem.INVALID_ARCHIVE, file.getName());
            List<ZipEntry> entries = new ArrayList<>();
            Set<String> names = new HashSet<>();
            Enumeration<? extends ZipEntry> enumeration = zip.entries();
            while (enumeration.hasMoreElements()) {
                progress(progress, 0, 0);
                ZipEntry entry = enumeration.nextElement();
                if (entries.size() >= MAX_ENTRIES) throw new Invalid(Problem.LIMIT, file.getName());
                String name = entry.getName();
                if (name.length() > 4096 || !names.add(name.replace('\\', '/').toLowerCase(Locale.ROOT))) {
                    throw new Invalid(Problem.INVALID_ARCHIVE, name);
                }
                long size = entry.getSize();
                long crc = entry.getCrc();
                if (size < 0 || size > Integer.MAX_VALUE || size > MAX_EXPANDED_BYTES - total ||
                        crc < 0 || crc > 0xffffffffL || entry.getCompressedSize() < 0 ||
                        entry.getCompressedSize() > length) {
                    throw new Invalid(Problem.LIMIT, name);
                }
                if (entry.getMethod() != ZipEntry.STORED && entry.getMethod() != ZipEntry.DEFLATED) {
                    throw new Invalid(Problem.INVALID_ARCHIVE, name);
                }
                total += size;
                entries.add(entry);
                if (size > 0) {
                    for (int shift = 0; shift < 32; shift += 8) crcs.write((int)(crc >>> shift) & 255);
                }
            }
            if (verifyPayload) {
                byte[] buffer = new byte[64 * 1024];
                long verified = 0;
                progress(progress, 0, total);
                for (ZipEntry entry : entries) {
                    CRC32 actual = new CRC32();
                    long count = 0;
                    try (InputStream input = zip.getInputStream(entry)) {
                        int received;
                        while ((received = input.read(buffer)) != -1) {
                            if (received == 0) throw new Invalid(Problem.CORRUPT_ENTRY, entry.getName());
                            if (received > entry.getSize() - count) throw new Invalid(Problem.CORRUPT_ENTRY, entry.getName());
                            actual.update(buffer, 0, received);
                            count += received;
                            verified += received;
                            progress(progress, verified, total);
                        }
                    }
                    if (count != entry.getSize() || actual.getValue() != entry.getCrc()) {
                        throw new Invalid(Problem.CORRUPT_ENTRY, entry.getName());
                    }
                }
                progress(progress, verified, total);
            }
        }
        if (!file.getCanonicalFile().equals(canonical) || !canonical.isFile() ||
                canonical.length() != length || canonical.lastModified() != modified) {
            throw new Invalid(Problem.CHANGED_FILE, file.getName());
        }
        return new Result(blockChecksum(crcs.toByteArray()), total, verifyPayload);
    }

    /*
     * Derived from the RSA Data Security, Inc. MD4 Message-Digest Algorithm,
     * as retained in src/idlib/hashing/MD4.cpp and specified by RFC 1320.
     * This fold is a historical PK4 compatibility value, not authentication.
     *
     * Copyright (C) 1991-2, RSA Data Security, Inc. Created 1991. All
     * rights reserved.
     *
     * License to copy and use this software is granted provided that it
     * is identified as the "RSA Data Security, Inc. MD4 Message-Digest
     * Algorithm" in all material mentioning or referencing this software
     * or this function.
     *
     * License is also granted to make and use derivative works provided
     * that such works are identified as "derived from the RSA Data
     * Security, Inc. MD4 Message-Digest Algorithm" in all material
     * mentioning or referencing the derived work.
     *
     * RSA Data Security, Inc. makes no representations concerning either
     * the merchantability of this software or the suitability of this
     * software for any particular purpose. It is provided "as is"
     * without express or implied warranty of any kind.
     *
     * These notices must be retained in any copies of any part of this
     * documentation and/or software.
     */
    static int blockChecksum(byte[] bytes) {
        if (bytes.length > 4 * MAX_ENTRIES) throw new IllegalArgumentException("CRC list exceeds PK4 limit");
        int paddedLength = (bytes.length + 9 + 63) & ~63;
        byte[] padded = new byte[paddedLength];
        System.arraycopy(bytes, 0, padded, 0, bytes.length);
        padded[bytes.length] = (byte)0x80;
        long bits = (long)bytes.length * 8;
        for (int i = 0; i < 8; ++i) padded[paddedLength - 8 + i] = (byte)(bits >>> (8 * i));
        int[] state = {0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476};
        int[][] rotations = {{3,7,11,19}, {3,5,9,13}, {3,9,11,15}};
        int[] lastOrder = {0,8,4,12,2,10,6,14,1,9,5,13,3,11,7,15};
        int[] words = new int[16];
        for (int offset = 0; offset < paddedLength; offset += 64) {
            for (int i = 0; i < 16; ++i) {
                int at = offset + i * 4;
                words[i] = (padded[at] & 255) | ((padded[at+1] & 255) << 8) |
                           ((padded[at+2] & 255) << 16) | ((padded[at+3] & 255) << 24);
            }
            int[] work = state.clone();
            for (int round = 0; round < 3; ++round) {
                for (int step = 0; step < 16; ++step) {
                    int a = (-step) & 3;
                    int b = work[(a+1)&3], c = work[(a+2)&3], d = work[(a+3)&3];
                    int term = round == 0 ? (b & c) | (~b & d) :
                               round == 1 ? (b & c) | (b & d) | (c & d) : b ^ c ^ d;
                    int index = round == 0 ? step : round == 1 ? (step % 4) * 4 + step / 4 : lastOrder[step];
                    int constant = round == 0 ? 0 : round == 1 ? 0x5a827999 : 0x6ed9eba1;
                    work[a] = Integer.rotateLeft(work[a] + term + words[index] + constant, rotations[round][step&3]);
                }
            }
            for (int i = 0; i < 4; ++i) state[i] += work[i];
        }
        return state[0] ^ state[1] ^ state[2] ^ state[3];
    }
}
