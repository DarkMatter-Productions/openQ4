#!/usr/bin/env python3
"""Verify AND-03 zero-permission removable storage placement, in-place SAF PK4
verification/FD export, non-seekable provider copy fallback, and SD unmount/SAF
revocation recovery without leaving private saves on removable media."""
from __future__ import annotations

import argparse
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import xml.etree.ElementTree as ET

from android_document_source import SOURCES as PROVIDER_SOURCES

ROOT = Path(__file__).resolve().parents[2]

EXTRA_SOURCES = {
    'android/content/SharedPreferences.java': r'''
package android.content;
import java.util.*;
public class SharedPreferences {
    public final Map<String,String> values = new HashMap<>();
    public String getString(String key, String fallback) { return values.getOrDefault(key, fallback); }
    public Editor edit() { return new Editor(); }
    public class Editor {
        private final Map<String,String> pending = new HashMap<>();
        public Editor putString(String key, String value) { pending.put(key, value); return this; }
        public void apply() {
            pending.forEach((k, v) -> { if (v == null) values.remove(k); else values.put(k, v); });
        }
    }
}
''',
    'android/os/Environment.java': r'''
package android.os;
import java.io.File;
import java.util.*;
public final class Environment {
    public static final String MEDIA_MOUNTED = "mounted", MEDIA_UNMOUNTED = "unmounted";
    public static final Set<String> unmounted = new HashSet<>();
    public static final Set<String> removable = new HashSet<>();
    public static String getExternalStorageState(File path) {
        return path != null && !unmounted.contains(path.getAbsolutePath()) ? MEDIA_MOUNTED : MEDIA_UNMOUNTED;
    }
    public static boolean isExternalStorageRemovable(File path) {
        return path != null && removable.contains(path.getAbsolutePath());
    }
}
''',
    'android/os/StatFs.java': r'''
package android.os;
import java.io.File;
public final class StatFs {
    private final File path;
    public StatFs(String path) { this.path = new File(path); }
    public long getAvailableBytes() { return path.getUsableSpace(); }
}
''',
    'android/content/res/AssetManager.java': r'''
package android.content.res;
import java.io.*;
public final class AssetManager {
    public File root;
    public int opens;
    public InputStream open(String name) throws IOException { ++opens; return new FileInputStream(new File(root, name)); }
    public String[] list(String name) { return new File(root, name).list(); }
}
''',
    'android/content/Context.java': r'''
package android.content;
import android.content.res.AssetManager;
import java.io.File;
public class Context {
    public static final int MODE_PRIVATE = 0;
    public Context application = this;
    public File files, cache, external;
    public File[] externalDirs, externalCacheDirs;
    public AssetManager assets;
    public ContentResolver resolver;
    public SharedPreferences prefs = new SharedPreferences();
    public Context getApplicationContext() { return application; }
    public File getExternalFilesDir(String type) { return external; }
    public File[] getExternalFilesDirs(String type) { return externalDirs; }
    public File[] getExternalCacheDirs() { return externalCacheDirs; }
    public File getFilesDir() { return files; }
    public File getCacheDir() { return cache; }
    public AssetManager getAssets() { return assets; }
    public ContentResolver getContentResolver() { return resolver; }
    public SharedPreferences getSharedPreferences(String name, int mode) { return prefs; }
}
''',
    'android/util/Log.java': r'''
package android.util;
public final class Log { public static int e(String tag, String message, Throwable error) { return 0; } }
''',
    'com/darkmatter/openq4/RemovableSafStorageTest.java': r'''
package com.darkmatter.openq4;

import android.content.*;
import android.content.res.*;
import android.net.Uri;
import android.os.*;
import android.system.*;
import java.io.*;
import java.nio.channels.FileChannel;
import java.nio.charset.StandardCharsets;
import java.nio.file.*;
import java.security.MessageDigest;
import java.util.*;
import java.util.zip.*;

public final class RemovableSafStorageTest {
    private static int checks = 0;
    private static void require(boolean cond, String msg) {
        ++checks;
        if (!cond) throw new AssertionError("FAIL: " + msg);
    }

    private static String sha(byte[] data) throws Exception {
        return HexFormat.of().formatHex(MessageDigest.getInstance("SHA-256").digest(data));
    }

    private static void writeFile(Path path, byte[] data) throws Exception {
        Files.createDirectories(path.getParent());
        Files.write(path, data);
    }

    private static byte[] buildPk4(String entryName, byte[] payload, int method) throws Exception {
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        try (ZipOutputStream zip = new ZipOutputStream(out)) {
            zip.setMethod(method);
            ZipEntry entry = new ZipEntry(entryName);
            if (method == ZipEntry.STORED) {
                entry.setSize(payload.length);
                CRC32 crc = new CRC32();
                crc.update(payload);
                entry.setCrc(crc.getValue());
            }
            zip.putNextEntry(entry);
            zip.write(payload);
            zip.closeEntry();
        }
        return out.toByteArray();
    }

    static final class SeekableFileProvider extends DocumentSourceTest.Provider {
        final Map<String, Path> files = new HashMap<>();
        final Map<String, Long> offsets = new HashMap<>();
        final Map<String, Long> lengths = new HashMap<>();
        final List<ParcelFileDescriptor> issued = new ArrayList<>();
        final List<Closeable> rawHandles = new ArrayList<>();
        int nextNativeFd = 100;
        boolean failSecondOpen;
        boolean markNonSeekable;

        void putFile(String id, Path path, long offset, long length) {
            files.put(id, path);
            offsets.put(id, offset);
            lengths.put(id, length);
        }

        @Override
        public AssetFileDescriptor openAssetFileDescriptor(Uri uri, String mode, CancellationSignal signal) throws FileNotFoundException {
            if (denyOpen) throw new SecurityException("SAF grant revoked");
            if (failSecondOpen && issued.size() >= 1) throw new SecurityException("SD removed mid-open");
            Path path = files.get(uri.id);
            if (path == null) return super.openAssetFileDescriptor(uri, mode, signal);
            try {
                RandomAccessFile raf = new RandomAccessFile(path.toFile(), "r");
                FileDescriptor fd = raf.getFD();
                long totalSize = raf.length();
                Os.stats.put(fd, new StructStat(OsConstants.S_IFREG | 0444, totalSize));
                if (markNonSeekable) Os.nonSeekable.add(fd);
                ParcelFileDescriptor pfd = new ParcelFileDescriptor(fd, nextNativeFd++, raf);
                issued.add(pfd);
                rawHandles.add(raf);
                long off = offsets.getOrDefault(uri.id, 0L);
                long len = lengths.getOrDefault(uri.id, AssetFileDescriptor.UNKNOWN_LENGTH);
                return new AssetFileDescriptor(pfd, off, len);
            } catch (IOException error) {
                FileNotFoundException fnf = new FileNotFoundException(uri.id);
                fnf.initCause(error);
                throw fnf;
            }
        }
    }

    public static void main(String[] args) throws Exception {
        Path root = Path.of(args[0]);

        // 1. Build stored + deflated PK4s and verify FileChannel parity against File path (including non-zero offset slice!).
        byte[] storedBody = new byte[96 * 1024];
        byte[] deflatedBody = new byte[128 * 1024];
        for (int i = 0; i < storedBody.length; ++i) storedBody[i] = (byte) ((i * 31 + 7) & 255);
        for (int i = 0; i < deflatedBody.length; ++i) deflatedBody[i] = (byte) (((i / 17) ^ (i % 19)) & 255);
        byte[] pk1Bytes = buildPk4("textures/a.bin", storedBody, ZipEntry.STORED);
        byte[] pk2Bytes = buildPk4("maps/b.bin", deflatedBody, ZipEntry.DEFLATED);

        Path pk1File = root.resolve("source/pak001.pk4");
        Path pk2File = root.resolve("source/pak002.pk4");
        writeFile(pk1File, pk1Bytes);
        writeFile(pk2File, pk2Bytes);

        // Sliced container with 137-byte prefix and 61-byte suffix around pak002.pk4.
        Path slicedPk2 = root.resolve("source/sliced_pak002.container");
        ByteArrayOutputStream slicedOut = new ByteArrayOutputStream();
        slicedOut.write(new byte[137]);
        slicedOut.write(pk2Bytes);
        slicedOut.write(new byte[61]);
        writeFile(slicedPk2, slicedOut.toByteArray());

        Pk4Checksum.Result ref1 = Pk4Checksum.read(pk1File.toFile(), true, null);
        Pk4Checksum.Result ref2 = Pk4Checksum.read(pk2File.toFile(), true, null);
        try (FileInputStream in = new FileInputStream(slicedPk2.toFile())) {
            Pk4Checksum.Result ch2 = Pk4Checksum.read(in.getChannel(), "pak002.pk4", 137, pk2Bytes.length, true, null);
            require(ch2.checksum == ref2.checksum && ch2.expandedBytes == ref2.expandedBytes && ch2.payloadVerified,
                "FileChannel sliced PK4 checksum/size mismatch");
        }

        // Corrupt payload in channel must be rejected with CORRUPT_ENTRY.
        byte[] corruptBytes = pk1Bytes.clone();
        corruptBytes[corruptBytes.length / 2] ^= (byte) 0xff;
        Path corruptFile = root.resolve("source/corrupt.pk4");
        writeFile(corruptFile, corruptBytes);
        boolean corruptCaught = false;
        try (FileInputStream in = new FileInputStream(corruptFile.toFile())) {
            Pk4Checksum.read(in.getChannel(), "corrupt.pk4", 0, corruptBytes.length, true, null);
        } catch (Pk4Checksum.Invalid invalid) {
            corruptCaught = invalid.problem == Pk4Checksum.Problem.CORRUPT_ENTRY;
        }
        require(corruptCaught, "corrupt FileChannel PK4 payload was accepted");

        // 2. Removable SD volume discovery & placement:
        //    retailRoot, packageRoot, and cacheRoot move to SD card; private saves stay in internal filesDir/saves!
        File internalFiles = root.resolve("internal/files").toFile();
        File internalCache = root.resolve("internal/cache").toFile();
        File primaryExtFiles = root.resolve("primary/files").toFile();
        File primaryExtCache = root.resolve("primary/cache").toFile();
        File sdExtFiles = root.resolve("sdcard/files").toFile();
        File sdExtCache = root.resolve("sdcard/cache").toFile();
        File unmountedSdFiles = root.resolve("sdcard_missing/files").toFile();
        for (File dir : List.of(internalFiles, internalCache, primaryExtFiles, primaryExtCache, sdExtFiles, sdExtCache)) {
            dir.mkdirs();
        }
        Environment.removable.add(sdExtFiles.getAbsolutePath());
        Environment.removable.add(unmountedSdFiles.getAbsolutePath());
        Environment.unmounted.add(unmountedSdFiles.getAbsolutePath());

        List<StorageVolumes.Volume> volumes = StorageVolumes.discover(
            new File[] { primaryExtFiles, sdExtFiles, unmountedSdFiles, null },
            new File[] { primaryExtCache, sdExtCache, null, null },
            StorageVolumes.ANDROID_PROBE);
        require(volumes.size() == 2 && !volumes.get(0).removable && volumes.get(1).removable,
            "expected primary + mounted removable SD card (skipping null/unmounted)");
        String sdId = volumes.get(1).id;
        require(StorageVolumes.isRemovableId(sdId), "SD volume id must be marked removable");

        StorageVolumes.Selection primarySel = StorageVolumes.select(StorageVolumes.ID_PRIMARY, volumes, internalFiles, internalCache);
        require(!primarySel.unavailable && primarySel.retailRoot.equals(primaryExtFiles) &&
            primarySel.packageRoot.equals(internalFiles) && primarySel.cacheRoot.equals(internalCache) &&
            primarySel.saveRoot.equals(new File(internalFiles, "saves")),
            "primary storage selection mismatch");

        StorageVolumes.Selection sdSel = StorageVolumes.select(sdId, volumes, internalFiles, internalCache);
        require(!sdSel.unavailable && sdSel.retailRoot.equals(sdExtFiles) &&
            sdSel.packageRoot.equals(sdExtFiles) && sdSel.cacheRoot.equals(sdExtCache) &&
            sdSel.saveRoot.equals(new File(internalFiles, "saves")),
            "removable SD selection must place retail/packages/cache on SD while keeping saves internal");

        // 3. Prepare bundled package fixture and private save file.
        Path saveFile = internalFiles.toPath().resolve("saves/baseoq4/campaign.save");
        writeFile(saveFile, "do-not-move-to-sd".getBytes(StandardCharsets.UTF_8));
        Path assetsRoot = root.resolve("assets");
        StringBuilder manifest = new StringBuilder("openQ4-package-v1\n");
        for (String name : List.of("mod.json", "pak0.pk4", "pak1.pk4", "pak2.pk4", "pak3.pk4", "zpak_english_awakening.pk4")) {
            byte[] data = ("bundled-" + name).getBytes(StandardCharsets.UTF_8);
            writeFile(assetsRoot.resolve("baseoq4/" + name), data);
            manifest.append(sha(data)).append('\t').append(data.length).append('\t').append(name).append('\n');
        }
        byte[] manifestBytes = manifest.toString().getBytes(StandardCharsets.US_ASCII);
        String pkgVersion = sha(manifestBytes);
        writeFile(assetsRoot.resolve("openq4-package-manifest.txt"), manifestBytes);
        writeFile(assetsRoot.resolve("openq4-package-version.txt"), pkgVersion.getBytes(StandardCharsets.US_ASCII));

        // 4. End-to-end SetupWork with direct SAF + removable SD card:
        //    - Retail PK4s are verified IN PLACE via seekable FDs (ZERO copy into q4base/)!
        //    - Bundled baseoq4 package extracts onto SD card (not internal storage)!
        //    - Private saves remain untouched in internal storage!
        List<RetailData.Expected> catalogue = List.of(
            new RetailData.Expected("pak001.pk4", ref1.checksum, true),
            new RetailData.Expected("pak002.pk4", ref2.checksum, true));

        Context app = new Context();
        app.files = internalFiles;
        app.cache = internalCache;
        app.external = primaryExtFiles;
        app.externalDirs = new File[] { primaryExtFiles, sdExtFiles };
        app.externalCacheDirs = new File[] { primaryExtCache, sdExtCache };
        app.assets = new AssetManager();
        app.assets.root = assetsRoot.toFile();
        app.prefs.edit().putString(StorageVolumes.PREF_VOLUME, sdId).apply();

        SeekableFileProvider saf = new SeekableFileProvider();
        saf.listings.put(DocumentSourceTest.ROOT, List.of(
            DocumentSourceTest.file("id1", "pak001.pk4", (long) pk1Bytes.length),
            DocumentSourceTest.file("id2", "pak002.pk4", (long) pk2Bytes.length),
            DocumentSourceTest.file("ignored", "game300.pk4", 32L)));
        saf.putFile("id1", pk1File, 0, pk1Bytes.length);
        saf.putFile("id2", slicedPk2, 137, pk2Bytes.length);
        app.resolver = saf;

        SetupWork directWork = new SetupWork(app, DocumentSourceTest.TREE, catalogue, true);
        RetailData.Report directReport = directWork.run(new SetupTask.Reporter() {
            public boolean cancelled() { return false; }
            public boolean update(SetupTask.Phase phase, String name, int done, int count, long bytes, long total) { return true; }
        });
        require(directReport.ready() && directWork.usedDirectSaf() && !directWork.fellBackFromDirectSaf(),
            "seekable SAF folder should verify in place without copy");
        require(!Files.exists(sdExtFiles.toPath().resolve("q4base/pak001.pk4")) &&
                !Files.exists(primaryExtFiles.toPath().resolve("q4base/pak001.pk4")),
            "in-place SAF mode must NOT duplicate PK4 archives into q4base/");
        require(Files.exists(sdExtFiles.toPath().resolve("packages/" + pkgVersion + "/.ready")),
            "bundled baseoq4 package should be extracted onto selected SD card");
        require(!Files.exists(internalFiles.toPath().resolve("packages/" + pkgVersion + "/.ready")),
            "bundled package should not consume internal storage when SD card is selected");
        require(!app.prefs.getString(SafPk4Mount.PREF_DIRECT_TREE, "").isEmpty(),
            "persisted direct SAF tree URI not saved");
        for (ParcelFileDescriptor pfd : saf.issued) require(pfd.closed, "verification descriptor leaked");

        // 5. OpenMount for native engine launch: detaches read-only FDs and formats OPENQ4_ANDROID_SAF_PK4_FDS.
        saf.issued.clear();
        saf.nextNativeFd = 100;
        try (SafPk4Mount.OpenMount mount = SafPk4Mount.openForEngine(app.resolver, DocumentSourceTest.TREE)) {
            require(mount.count == 2, "expected 2 detached SAF PK4 FDs");
            require(mount.envValue.contains("pak001.pk4=100:0:" + pk1Bytes.length) &&
                    mount.envValue.contains("pak002.pk4=101:137:" + pk2Bytes.length),
                "unexpected OPENQ4_ANDROID_SAF_PK4_FDS manifest: " + mount.envValue);
            mount.markHandedOff();
        }
        // Clean up our test RAF streams since there's no real native consumer in JVM.
        for (ParcelFileDescriptor pfd : saf.issued) {
            require(pfd.detached, "engine handoff must detach FDs");
        }
        for (Closeable handle : saf.rawHandles) {
            try { handle.close(); } catch (IOException ignored) {}
        }
        saf.rawHandles.clear();

        // 6. Mid-open failure / SD removal during openForEngine must close all previously opened descriptors cleanly!
        saf.issued.clear();
        saf.failSecondOpen = true;
        boolean failedMidOpen = false;
        try {
            SafPk4Mount.openForEngine(app.resolver, DocumentSourceTest.TREE);
        } catch (IOException expected) {
            failedMidOpen = true;
        }
        require(failedMidOpen && saf.issued.size() == 1 && saf.issued.get(0).closed && !saf.issued.get(0).detached,
            "mid-open SAF failure leaked an already-opened descriptor");
        saf.failSecondOpen = false;

        // 7. Ejecting the selected SD card fails cleanly without touching saves or silently writing to internal storage!
        Environment.unmounted.add(sdExtFiles.getAbsolutePath());
        StorageVolumes.Selection ejected = StorageVolumes.resolve(app, app.prefs);
        require(ejected.unavailable && ejected.retailRoot == null && ejected.saveRoot.equals(new File(internalFiles, "saves")),
            "unmounted SD selection must fail cleanly and preserve internal saveRoot");
        boolean ejectedBlocked = false;
        try {
            new SetupWork(app, null, catalogue, false).run(new SetupTask.Reporter() {
                public boolean cancelled() { return false; }
                public boolean update(SetupTask.Phase phase, String name, int done, int count, long bytes, long total) { return true; }
            });
        } catch (RetailImport.Failure failure) {
            ejectedBlocked = failure.code == RetailImport.Code.DESTINATION_UNAVAILABLE;
        }
        require(ejectedBlocked, "unmounted SD card must report DESTINATION_UNAVAILABLE");
        Environment.unmounted.remove(sdExtFiles.getAbsolutePath());

        // 8. Non-seekable / cloud SAF provider automatically falls back to verified copy flow!
        app.prefs.edit().putString(StorageVolumes.PREF_VOLUME, StorageVolumes.ID_PRIMARY).apply();
        DocumentSourceTest.Provider cloud = new DocumentSourceTest.Provider();
        cloud.listings.put(DocumentSourceTest.ROOT, List.of(
            DocumentSourceTest.file("c1", "pak001.pk4", (long) pk1Bytes.length),
            DocumentSourceTest.file("c2", "pak002.pk4", (long) pk2Bytes.length)));
        cloud.bytes.put("c1", pk1Bytes);
        cloud.bytes.put("c2", pk2Bytes);
        app.resolver = cloud;
        SetupWork fallbackWork = new SetupWork(app, DocumentSourceTest.TREE, catalogue, true);
        RetailData.Report fallbackReport = fallbackWork.run(new SetupTask.Reporter() {
            public boolean cancelled() { return false; }
            public boolean update(SetupTask.Phase phase, String name, int done, int count, long bytes, long total) { return true; }
        });
        require(fallbackReport.ready() && !fallbackWork.usedDirectSaf() && fallbackWork.fellBackFromDirectSaf(),
            "non-seekable cloud provider must automatically fall back to verified copy");
        require(Files.exists(primaryExtFiles.toPath().resolve("q4base/pak001.pk4")) &&
                Files.exists(primaryExtFiles.toPath().resolve("q4base/pak002.pk4")),
            "fallback copy did not populate q4base/");
        require(app.prefs.getString(SafPk4Mount.PREF_DIRECT_TREE, "").isEmpty(),
            "fallback copy must clear direct SAF URI");

        // Private saves must be untouched through EVERY scenario!
        require(Files.readString(saveFile).equals("do-not-move-to-sd"), "private save was modified or moved");
        System.out.println("PASS: RemovableSafStorageTest (" + checks + " checks: zero-permission SD volume placement, "
            + "FileChannel sliced PK4 checksum parity, zero-copy SAF mount & FD export, mid-open cleanup, "
            + "SD unmount recovery, non-seekable copy fallback, and internal save preservation)");
    }
}
''',
}


def check_manifest() -> None:
    ns = '{http://schemas.android.com/apk/res/android}'
    manifest = ET.parse(ROOT / 'mobile/android/app/src/main/AndroidManifest.xml')
    permissions = [node.get(ns + 'name') or '' for node in manifest.iter('uses-permission')]
    for perm in permissions:
        assert 'EXTERNAL_STORAGE' not in perm and 'MANAGE_EXTERNAL_STORAGE' not in perm, (
            f'Manifest must not request broad storage permission: {perm}'
        )


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    java_home = os.environ.get('JAVA_HOME', '')
    parser.add_argument('--javac', default=shutil.which('javac') or (str(Path(java_home) / 'bin/javac') if java_home else None))
    args = parser.parse_args()
    if not args.javac:
        parser.error('a JDK is required')
    check_manifest()
    (ROOT / '.tmp').mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='android-removable-saf-', dir=ROOT / '.tmp') as temporary:
        scratch = Path(temporary)
        paths = []
        for name, text in {**PROVIDER_SOURCES, **EXTRA_SOURCES}.items():
            path = scratch / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(text, encoding='utf-8')
            paths.append(str(path))
        production = ROOT / 'mobile/android/app/src/main/java/com/darkmatter/openq4'
        for name in ('Pk4Checksum.java', 'RetailData.java', 'RetailImport.java', 'DocumentSource.java',
                     'SafPk4Mount.java', 'StorageVolumes.java', 'PackageStorage.java', 'SetupTask.java',
                     'StorageSession.java', 'SetupWork.java', 'SetupDiagnostics.java'):
            paths.append(str(production / name))
        classes = scratch / 'classes'
        classes.mkdir()
        javac = Path(args.javac).resolve()
        java = javac.with_name('java.exe' if os.name == 'nt' else 'java')
        subprocess.run([str(javac), '--release', '17', '-d', str(classes), *paths], check=True)
        subprocess.run([str(java), '-cp', str(classes), 'com.darkmatter.openq4.RemovableSafStorageTest', str(scratch)], check=True)


if __name__ == '__main__':
    main()
