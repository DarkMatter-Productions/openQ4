// SPDX-License-Identifier: GPL-3.0-or-later
package com.darkmatter.openq4;

import android.content.ContentResolver;
import android.content.res.AssetFileDescriptor;
import android.net.Uri;
import android.os.ParcelFileDescriptor;
import android.system.ErrnoException;
import android.system.Os;
import android.system.OsConstants;
import android.system.StructStat;
import java.io.Closeable;
import java.io.File;
import java.io.FileDescriptor;
import java.io.FileInputStream;
import java.io.IOException;
import java.io.InterruptedIOException;
import java.nio.channels.FileChannel;
import java.util.ArrayList;
import java.util.Comparator;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;

/**
 * In-place read-only SAF PK4 verification and descriptor export.
 *
 * When a persisted ACTION_OPEN_DOCUMENT_TREE provider exposes seekable regular
 * file descriptors (such as local shared storage or a removable SD card),
 * openQ4 verifies the archives directly via FileChannel and passes read-only
 * detached FDs to the native filesystem in OPENQ4_ANDROID_SAF_PK4_FDS without
 * duplicating gigabytes of retail media.
 *
 * Providers that return pipes, sockets, virtual streams, or unstatable/cloud
 * descriptors are detected cleanly and fall back to the verified copy flow.
 */
final class SafPk4Mount {
    static final String PREF_DIRECT_TREE = "saf_direct_tree";
    static final String ENV_SAF_PK4_FDS = "OPENQ4_ANDROID_SAF_PK4_FDS";
    static final int MAX_FILES = 128;

    interface DescriptorSource extends RetailImport.Source {
        AssetFileDescriptor openDescriptor(RetailImport.Entry entry) throws IOException;
    }

    interface FdProbe {
        boolean isSeekableRegular(FileDescriptor fd) throws IOException;
        long statSize(FileDescriptor fd) throws IOException;
    }

    static final FdProbe ANDROID_PROBE = new FdProbe() {
        @Override
        public boolean isSeekableRegular(FileDescriptor fd) throws IOException {
            if (fd == null || !fd.valid()) return false;
            try {
                StructStat st = Os.fstat(fd);
                if (st == null || !OsConstants.S_ISREG(st.st_mode) || st.st_size < 22) return false;
                return Os.lseek(fd, 0, OsConstants.SEEK_CUR) >= 0;
            } catch (ErrnoException error) {
                return false;
            }
        }

        @Override
        public long statSize(FileDescriptor fd) throws IOException {
            try {
                StructStat st = Os.fstat(fd);
                return st == null ? -1 : st.st_size;
            } catch (ErrnoException error) {
                throw new IOException("Cannot stat SAF descriptor", error);
            }
        }
    };

    static final class VerifyOutcome {
        final boolean supported;
        final RetailData.Report report;
        final String fallbackReason;

        private VerifyOutcome(boolean supported, RetailData.Report report, String fallbackReason) {
            this.supported = supported;
            this.report = report;
            this.fallbackReason = fallbackReason;
        }

        static VerifyOutcome direct(RetailData.Report report) {
            return new VerifyOutcome(true, report, "");
        }

        static VerifyOutcome fallback(String reason) {
            return new VerifyOutcome(false, null, reason == null ? "" : reason);
        }
    }

    static final class OpenMount implements Closeable {
        final String envValue;
        final int count;
        private final List<Integer> detachedFds;
        private boolean handedOff;

        OpenMount(String envValue, int count, List<Integer> detachedFds) {
            this.envValue = envValue;
            this.count = count;
            this.detachedFds = detachedFds;
        }

        /** Marks descriptors transferred to the native engine environment. */
        void markHandedOff() {
            handedOff = true;
        }

        @Override
        public void close() {
            if (handedOff) return;
            for (int fd : detachedFds) {
                try {
                    ParcelFileDescriptor.adoptFd(fd).close();
                } catch (IOException | RuntimeException ignored) {}
            }
            detachedFds.clear();
        }
    }

    private static final class Slice {
        final long startOffset;
        final long length;
        Slice(long startOffset, long length) {
            this.startOffset = startOffset;
            this.length = length;
        }
    }

    private SafPk4Mount() {}

    private static boolean validArchiveName(String name) {
        if (name == null || name.isEmpty() || name.length() > 128) return false;
        if (name.startsWith(".") || name.startsWith(" ") || name.endsWith(" ")) return false;
        if (name.contains("..")) return false;
        for (int i = 0; i < name.length(); ++i) {
            char c = name.charAt(i);
            if (c < 0x20 || c == 0x7f || c == '/' || c == '\\' || c == ':' || c == ';' || c == '=') return false;
        }
        String lower = name.toLowerCase(Locale.ROOT);
        return lower.length() > 4 && lower.endsWith(".pk4");
    }

    private static Slice resolveSlice(AssetFileDescriptor afd, FdProbe probe) throws IOException {
        if (afd == null) return null;
        ParcelFileDescriptor pfd = afd.getParcelFileDescriptor();
        if (pfd == null) return null;
        FileDescriptor fd = pfd.getFileDescriptor();
        if (fd == null || !probe.isSeekableRegular(fd)) return null;
        long startOffset = afd.getStartOffset();
        if (startOffset < 0) return null;
        long fileSize = probe.statSize(fd);
        if (fileSize < 22 || startOffset > fileSize) return null;
        long declared = afd.getDeclaredLength();
        long length = declared == AssetFileDescriptor.UNKNOWN_LENGTH ? (fileSize - startOffset) : declared;
        if (length < 22 || length > Integer.MAX_VALUE || length > fileSize - startOffset) return null;
        return new Slice(startOffset, length);
    }

    private static void reportProgress(RetailData.Progress progress, RetailData.Phase phase,
                                       String name, int done, int totalFiles, long bytes, long totalBytes) throws IOException {
        if (Thread.currentThread().isInterrupted() ||
                (progress != null && !progress.update(phase, name, done, totalFiles, bytes, totalBytes))) {
            throw new InterruptedIOException("SAF verification cancelled");
        }
    }

    /**
     * Probes every .pk4 in the SAF tree for seekable regular-file access and
     * verifies metadata + full uncompressed payloads directly in place.
     */
    static VerifyOutcome verifyInPlace(DescriptorSource source, List<RetailData.Expected> expected,
                                       FdProbe probe, RetailData.Progress progress) throws IOException {
        reportProgress(progress, RetailData.Phase.INSPECTING, "", 0, 0, 0, 0);
        List<RetailImport.Entry> raw = source.entries();
        if (raw.size() > MAX_FILES) {
            throw new RetailImport.Failure(RetailImport.Code.LIMIT, "", null);
        }

        List<RetailImport.Entry> candidates = new ArrayList<>();
        Set<String> seenNames = new HashSet<>();
        List<RetailData.Issue> issues = new ArrayList<>();
        for (RetailImport.Entry entry : raw) {
            if (RetailData.ignoredGameCode(entry.name)) continue;
            if (!validArchiveName(entry.name)) {
                throw new RetailImport.Failure(RetailImport.Code.INVALID_NAME, entry.name, null);
            }
            String lower = entry.name.toLowerCase(Locale.ROOT);
            if (!seenNames.add(lower)) {
                issues.add(new RetailData.Issue(RetailData.Code.DUPLICATE_ARCHIVE, entry.name, true));
                continue;
            }
            candidates.add(entry);
        }
        if (candidates.isEmpty() && issues.isEmpty()) {
            return VerifyOutcome.fallback("No .pk4 files found in selected SAF tree");
        }
        candidates.sort(Comparator.comparing(e -> e.name.toLowerCase(Locale.ROOT)));

        Map<String, RetailData.Expected> catalogue = new HashMap<>();
        for (RetailData.Expected item : expected) {
            catalogue.put(item.name.toLowerCase(Locale.ROOT), item);
        }

        // First pass: probe seekability & metadata to compute exact expanded-byte total.
        List<Long> expandedSizes = new ArrayList<>(candidates.size());
        long totalExpanded = 0;
        for (int index = 0; index < candidates.size(); ++index) {
            RetailImport.Entry entry = candidates.get(index);
            reportProgress(progress, RetailData.Phase.INSPECTING, entry.name, index, candidates.size(), 0, 0);
            try (AssetFileDescriptor afd = source.openDescriptor(entry)) {
                Slice slice = resolveSlice(afd, probe);
                if (slice == null) {
                    return VerifyOutcome.fallback("Non-seekable or non-regular descriptor for " + entry.name);
                }
                try (FileInputStream stream = new FileInputStream(afd.getParcelFileDescriptor().getFileDescriptor())) {
                    FileChannel channel = stream.getChannel();
                    Pk4Checksum.Result meta = Pk4Checksum.read(channel, entry.name, slice.startOffset, slice.length, false, null);
                    expandedSizes.add(meta.expandedBytes);
                    totalExpanded += meta.expandedBytes;
                }
            } catch (Pk4Checksum.Invalid invalid) {
                expandedSizes.add(0L);
                issues.add(new RetailData.Issue(mapProblem(invalid.problem), entry.name, true));
            } catch (InterruptedIOException cancelled) {
                throw cancelled;
            } catch (IOException | RuntimeException error) {
                return VerifyOutcome.fallback("SAF descriptor probe failed for " + entry.name + ": " + error.getMessage());
            }
        }

        // Second pass: full uncompressed payload CRC verification + MD4 catalogue checks.
        final long grandTotal = totalExpanded;
        Map<String, RetailData.Archive> verified = new HashMap<>();
        long verifiedSoFar = 0;
        boolean hasBaseLanguage = false;
        reportProgress(progress, RetailData.Phase.VERIFYING, "", 0, candidates.size(), 0, grandTotal);
        for (int index = 0; index < candidates.size(); ++index) {
            RetailImport.Entry entry = candidates.get(index);
            String lower = entry.name.toLowerCase(Locale.ROOT);
            long expectedBytes = expandedSizes.get(index);
            long baseBytes = verifiedSoFar;
            int doneCount = index;
            try (AssetFileDescriptor afd = source.openDescriptor(entry)) {
                Slice slice = resolveSlice(afd, probe);
                if (slice == null) {
                    issues.add(new RetailData.Issue(RetailData.Code.UNREADABLE, entry.name, true));
                    continue;
                }
                Pk4Checksum.Result full;
                try (FileInputStream stream = new FileInputStream(afd.getParcelFileDescriptor().getFileDescriptor())) {
                    FileChannel channel = stream.getChannel();
                    full = Pk4Checksum.read(channel, entry.name, slice.startOffset, slice.length, true, (done, total) -> {
                        long clamped = Math.min(grandTotal, baseBytes + done);
                        reportProgress(progress, RetailData.Phase.VERIFYING, entry.name, doneCount, candidates.size(), clamped, grandTotal);
                        return true;
                    });
                }
                verifiedSoFar = Math.min(grandTotal, baseBytes + Math.max(expectedBytes, full.expandedBytes));
                if (isBaseLanguageArchive(lower)) hasBaseLanguage = true;
                RetailData.Expected item = catalogue.get(lower);
                if (item != null) {
                    if (full.checksum != item.checksum) {
                        issues.add(new RetailData.Issue(RetailData.Code.CHECKSUM_MISMATCH, entry.name, item.required, item.checksum, full.checksum));
                    } else {
                        verified.put(lower, new RetailData.Archive(new File(entry.name), slice.length, 0L, full));
                    }
                } else {
                    verified.put(lower, new RetailData.Archive(new File(entry.name), slice.length, 0L, full));
                    issues.add(new RetailData.Issue(RetailData.Code.UNRECOGNIZED_ARCHIVE, entry.name, false));
                }
            } catch (Pk4Checksum.Invalid invalid) {
                issues.add(new RetailData.Issue(mapProblem(invalid.problem), entry.name, true));
            } catch (InterruptedIOException cancelled) {
                throw cancelled;
            } catch (IOException error) {
                issues.add(new RetailData.Issue(RetailData.Code.UNREADABLE, entry.name, true));
            }
        }
        reportProgress(progress, RetailData.Phase.VERIFYING, "", candidates.size(), candidates.size(), totalExpanded, totalExpanded);

        for (RetailData.Expected item : expected) {
            String lower = item.name.toLowerCase(Locale.ROOT);
            boolean present = false;
            for (RetailImport.Entry entry : candidates) {
                if (entry.name.equalsIgnoreCase(item.name)) {
                    present = true;
                    break;
                }
            }
            if (!present) {
                if (item.required) {
                    issues.add(new RetailData.Issue(RetailData.Code.MISSING_REQUIRED, item.name, true));
                } else if (!isBaseLanguageArchive(lower)) {
                    issues.add(new RetailData.Issue(RetailData.Code.MISSING_OPTIONAL, item.name, false));
                }
            }
        }
        if (!hasBaseLanguage) {
            issues.add(new RetailData.Issue(RetailData.Code.MISSING_LANGUAGE, "", false));
        }
        return VerifyOutcome.direct(new RetailData.Report(new ArrayList<>(verified.values()), issues));
    }

    /**
     * Reopens every PK4 archive in the persisted SAF tree read-only and builds
     * the OPENQ4_ANDROID_SAF_PK4_FDS descriptor manifest for the native engine.
     */
    static OpenMount openForEngine(DescriptorSource source, FdProbe probe) throws IOException {
        List<RetailImport.Entry> raw = source.entries();
        if (raw.isEmpty()) throw new IOException("No PK4 archives available in selected SAF folder");
        if (raw.size() > MAX_FILES) throw new IOException("SAF folder exceeds PK4 archive limit");

        List<RetailImport.Entry> valid = new ArrayList<>();
        Set<String> seenNames = new HashSet<>();
        for (RetailImport.Entry entry : raw) {
            if (RetailData.ignoredGameCode(entry.name)) continue;
            if (!validArchiveName(entry.name)) throw new IOException("Invalid PK4 name in SAF tree: " + entry.name);
            String lower = entry.name.toLowerCase(Locale.ROOT);
            if (!seenNames.add(lower)) throw new IOException("Duplicate PK4 archive in SAF tree: " + entry.name);
            valid.add(entry);
        }
        if (valid.isEmpty()) throw new IOException("No valid PK4 archives found in selected SAF folder");
        valid.sort(Comparator.comparing(e -> e.name.toLowerCase(Locale.ROOT)));

        List<AssetFileDescriptor> opened = new ArrayList<>(valid.size());
        List<Slice> slices = new ArrayList<>(valid.size());
        boolean succeeded = false;
        try {
            for (RetailImport.Entry entry : valid) {
                AssetFileDescriptor afd = source.openDescriptor(entry);
                if (afd == null) throw new IOException("SAF provider returned null descriptor for " + entry.name);
                opened.add(afd);
                Slice slice = resolveSlice(afd, probe);
                if (slice == null) throw new IOException("SAF archive is no longer a seekable regular file: " + entry.name);
                slices.add(slice);
            }
            StringBuilder manifest = new StringBuilder();
            List<Integer> detached = new ArrayList<>(valid.size());
            try {
                for (int i = 0; i < valid.size(); ++i) {
                    ParcelFileDescriptor pfd = opened.get(i).getParcelFileDescriptor();
                    int fd = pfd.detachFd();
                    if (fd < 0) throw new IOException("Could not detach descriptor for " + valid.get(i).name);
                    detached.add(fd);
                    Slice slice = slices.get(i);
                    if (manifest.length() > 0) manifest.append(';');
                    manifest.append(valid.get(i).name)
                        .append('=').append(fd)
                        .append(':').append(slice.startOffset)
                        .append(':').append(slice.length);
                }
                succeeded = true;
                return new OpenMount(manifest.toString(), valid.size(), detached);
            } catch (IOException | RuntimeException error) {
                for (int fd : detached) {
                    try { ParcelFileDescriptor.adoptFd(fd).close(); } catch (IOException | RuntimeException ignored) {}
                }
                throw error;
            }
        } finally {
            if (!succeeded) {
                for (AssetFileDescriptor afd : opened) {
                    try { afd.close(); } catch (IOException | RuntimeException ignored) {}
                }
            }
        }
    }

    static OpenMount openForEngine(ContentResolver resolver, Uri tree) throws IOException {
        try (DocumentSource source = new DocumentSource(resolver, tree)) {
            return openForEngine(source, ANDROID_PROBE);
        }
    }

    private static boolean isBaseLanguageArchive(String lower) {
        for (String language : RetailData.LANGUAGES) {
            if (lower.equals("zpak_" + language + ".pk4")) return true;
        }
        return false;
    }

    private static RetailData.Code mapProblem(Pk4Checksum.Problem problem) {
        switch (problem) {
            case LIMIT: return RetailData.Code.LIMIT;
            case CORRUPT_ENTRY: return RetailData.Code.CORRUPT_ENTRY;
            case CHANGED_FILE: return RetailData.Code.CHANGED_FILE;
            default: return RetailData.Code.INVALID_ARCHIVE;
        }
    }
}
