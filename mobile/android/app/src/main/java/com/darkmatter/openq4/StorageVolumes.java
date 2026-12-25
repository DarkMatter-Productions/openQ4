// SPDX-License-Identifier: GPL-3.0-or-later
package com.darkmatter.openq4;

import android.content.Context;
import android.content.SharedPreferences;
import android.os.Environment;
import android.os.StatFs;
import java.io.File;
import java.io.IOException;
import java.util.ArrayList;
import java.util.Collections;
import java.util.HashSet;
import java.util.List;
import java.util.Set;

/**
 * Discovers and resolves zero-permission app-specific storage volumes
 * (internal shared storage and mounted removable SD cards) via
 * Context.getExternalFilesDirs / getExternalCacheDirs.
 *
 * Small private saves, configs and logs ALWAYS remain in internal app files
 * (filesDir/saves); large retail data, bundled baseoq4 packages and regenerable
 * caches can live on a selected removable volume.
 */
final class StorageVolumes {
    static final String PREF_VOLUME = "storage_volume";
    static final String ID_PRIMARY = "primary";

    interface Probe {
        boolean isMounted(File directory);
        boolean isRemovable(File directory);
        long availableBytes(File directory);
    }

    static final Probe ANDROID_PROBE = new Probe() {
        @Override
        public boolean isMounted(File directory) {
            if (directory == null) return false;
            try {
                return Environment.MEDIA_MOUNTED.equals(Environment.getExternalStorageState(directory));
            } catch (RuntimeException error) {
                return false;
            }
        }

        @Override
        public boolean isRemovable(File directory) {
            if (directory == null) return false;
            try {
                return Environment.isExternalStorageRemovable(directory);
            } catch (RuntimeException error) {
                return false;
            }
        }

        @Override
        public long availableBytes(File directory) {
            if (directory == null) return -1;
            File probe = directory;
            while (probe != null && !probe.exists()) probe = probe.getParentFile();
            if (probe == null) return -1;
            try {
                return new StatFs(probe.getAbsolutePath()).getAvailableBytes();
            } catch (RuntimeException error) {
                return -1;
            }
        }
    };

    static final class Volume {
        final String id;
        final File filesDir;
        final File cacheDir;
        final boolean removable;
        final long availableBytes;

        Volume(String id, File filesDir, File cacheDir, boolean removable, long availableBytes) {
            this.id = id;
            this.filesDir = filesDir;
            this.cacheDir = cacheDir;
            this.removable = removable;
            this.availableBytes = availableBytes;
        }
    }

    static final class Selection {
        final String selectedId;
        final Volume volume;
        final boolean unavailable;
        final File retailRoot;
        final File packageRoot;
        final File cacheRoot;
        final File saveRoot;

        Selection(String selectedId, Volume volume, boolean unavailable,
                  File retailRoot, File packageRoot, File cacheRoot, File saveRoot) {
            this.selectedId = selectedId;
            this.volume = volume;
            this.unavailable = unavailable;
            this.retailRoot = retailRoot;
            this.packageRoot = packageRoot;
            this.cacheRoot = cacheRoot;
            this.saveRoot = saveRoot;
        }
    }

    private StorageVolumes() {}

    static String canonicalKey(File directory) {
        try {
            return directory.getCanonicalPath();
        } catch (IOException error) {
            return directory.getAbsolutePath();
        }
    }

    static List<Volume> discover(File[] externalFilesDirs, File[] externalCacheDirs, Probe probe) {
        if (externalFilesDirs == null || externalFilesDirs.length == 0) return Collections.emptyList();
        List<Volume> volumes = new ArrayList<>();
        Set<String> seen = new HashSet<>();
        for (int index = 0; index < externalFilesDirs.length; ++index) {
            File filesDir = externalFilesDirs[index];
            if (filesDir == null || !probe.isMounted(filesDir)) continue;
            String canonical = canonicalKey(filesDir);
            if (!seen.add(canonical)) continue;
            boolean removable = index > 0 && probe.isRemovable(filesDir);
            String id = index == 0 ? ID_PRIMARY : "removable:" + canonical;
            File cacheDir = null;
            if (externalCacheDirs != null && index < externalCacheDirs.length) {
                File candidateCache = externalCacheDirs[index];
                if (candidateCache != null && probe.isMounted(candidateCache)) {
                    cacheDir = candidateCache;
                }
            }
            volumes.add(new Volume(id, filesDir, cacheDir, removable, probe.availableBytes(filesDir)));
        }
        return volumes;
    }

    static Selection select(String savedId, List<Volume> volumes, File internalFilesDir, File internalCacheDir) {
        String wanted = (savedId == null || savedId.isEmpty()) ? ID_PRIMARY : savedId;
        File saveRoot = internalFilesDir == null ? null : new File(internalFilesDir, "saves");
        Volume matched = null;
        for (Volume volume : volumes) {
            if (volume.id.equals(wanted)) {
                matched = volume;
                break;
            }
        }
        if (matched == null) {
            // If the player explicitly chose a removable volume and it is now
            // unmounted or removed, never silently redirect large writes to
            // internal storage or alter private saves.
            return new Selection(wanted, null, true, null, null, null, saveRoot);
        }
        File packageRoot = matched.removable ? matched.filesDir : internalFilesDir;
        File cacheRoot = (matched.removable && matched.cacheDir != null) ? matched.cacheDir : internalCacheDir;
        return new Selection(wanted, matched, false, matched.filesDir, packageRoot, cacheRoot, saveRoot);
    }

    static List<Volume> discover(Context context) {
        File[] files = null;
        File[] caches = null;
        try {
            files = context.getExternalFilesDirs(null);
        } catch (NoSuchMethodError | RuntimeException ignored) {
            // Host test stubs may expose only single-volume getExternalFilesDir.
        }
        if (files == null || files.length == 0) {
            File single = context.getExternalFilesDir(null);
            files = single == null ? new File[0] : new File[] { single };
            File cache = null;
            try { cache = context.getCacheDir(); } catch (NoSuchMethodError | RuntimeException ignored) {}
            caches = cache == null ? new File[0] : new File[] { cache };
            // Single-volume fallback path (used by legacy host test stubs without Environment).
            if (single == null) return Collections.emptyList();
            return Collections.singletonList(new Volume(ID_PRIMARY, single, cache, false, -1));
        }
        try {
            caches = context.getExternalCacheDirs();
        } catch (NoSuchMethodError | RuntimeException ignored) {
            caches = null;
        }
        return discover(files, caches, ANDROID_PROBE);
    }

    static Selection resolve(File[] externalFilesDirs, File[] externalCacheDirs,
                             File internalFilesDir, File internalCacheDir, SharedPreferences prefs) {
        String savedId = prefs == null ? ID_PRIMARY : prefs.getString(PREF_VOLUME, ID_PRIMARY);
        List<Volume> volumes = discover(externalFilesDirs, externalCacheDirs, ANDROID_PROBE);
        return select(savedId, volumes, internalFilesDir, internalCacheDir);
    }

    static Selection resolve(Context context, SharedPreferences prefs) {
        String savedId = prefs == null ? ID_PRIMARY : prefs.getString(PREF_VOLUME, ID_PRIMARY);
        File internalFiles = context.getFilesDir();
        File internalCache = null;
        try { internalCache = context.getCacheDir(); } catch (NoSuchMethodError | RuntimeException ignored) {}
        return select(savedId, discover(context), internalFiles, internalCache);
    }

    static Selection resolve(Context context) {
        SharedPreferences prefs = null;
        try {
            prefs = context.getSharedPreferences("setup", Context.MODE_PRIVATE);
        } catch (NoSuchMethodError | RuntimeException ignored) {}
        return resolve(context, prefs);
    }

    static boolean isRemovableId(String volumeId) {
        return volumeId != null && !volumeId.isEmpty() && !ID_PRIMARY.equals(volumeId);
    }
}
