// SPDX-License-Identifier: GPL-3.0-or-later
package com.darkmatter.openq4;

import android.content.Context;
import android.content.SharedPreferences;
import android.net.Uri;
import java.io.File;
import java.io.IOException;
import java.io.InterruptedIOException;
import java.util.List;
import java.util.ArrayList;

/** An operation owns application resources, never an Activity or its views. */
final class SetupWork implements SetupTask.Work<RetailData.Report> {
    private final Context context;
    private final Uri source;
    private final List<RetailData.Expected> expected;
    private final boolean tryDirectSaf;
    private volatile DocumentSource documents;
    private volatile boolean usedDirectSaf;
    private volatile boolean fellBackFromDirectSaf;

    SetupWork(Context context, Uri source) {
        this(context, source, RetailData.OFFICIAL, false);
    }

    SetupWork(Context context, Uri source, boolean tryDirectSaf) {
        this(context, source, RetailData.OFFICIAL, tryDirectSaf);
    }

    // The fixture catalogue exercises the complete pipeline with independent
    // test archives; production always selects the engine's official set.
    SetupWork(Context context, Uri source, List<RetailData.Expected> expected) {
        this(context, source, expected, false);
    }

    SetupWork(Context context, Uri source, List<RetailData.Expected> expected, boolean tryDirectSaf) {
        this.context = context.getApplicationContext();
        this.source = source;
        this.expected = new ArrayList<>(expected);
        this.tryDirectSaf = tryDirectSaf;
    }

    boolean usedDirectSaf() { return usedDirectSaf; }
    boolean fellBackFromDirectSaf() { return fellBackFromDirectSaf; }

    private SharedPreferences setupPrefs() {
        try {
            return context.getSharedPreferences("setup", Context.MODE_PRIVATE);
        } catch (NoSuchMethodError | RuntimeException ignored) {
            return null;
        }
    }

    @Override
    public RetailData.Report run(SetupTask.Reporter progress) throws Exception {
        Object owner = StorageSession.INSTANCE.beginSetup();
        try {
            SetupDiagnostics.record(context.getFilesDir(), source == null ? "Check installed game data" : "Import selected game data", null);
            SharedPreferences prefs = setupPrefs();
            StorageVolumes.Selection storage = StorageVolumes.resolve(context, prefs);
            if (storage.unavailable || storage.retailRoot == null || storage.packageRoot == null) {
                throw new RetailImport.Failure(RetailImport.Code.DESTINATION_UNAVAILABLE, "", null);
            }
            RetailData.Report report = null;
            if (source != null) {
                try (DocumentSource input = new DocumentSource(context.getContentResolver(), source)) {
                    documents = input;
                    if (progress.cancelled()) throw new InterruptedIOException("Setup cancelled");
                    if (tryDirectSaf) {
                        SafPk4Mount.VerifyOutcome direct = SafPk4Mount.verifyInPlace(
                            input, expected, SafPk4Mount.ANDROID_PROBE,
                            (phase, name, completed, files, bytes, total) ->
                                progress.update(phase == RetailData.Phase.INSPECTING ? SetupTask.Phase.CHECKING_DATA :
                                                SetupTask.Phase.VERIFYING_DATA, name, completed, files, bytes, total));
                        if (direct.supported) {
                            usedDirectSaf = true;
                            report = direct.report;
                            if (prefs != null) {
                                prefs.edit().putString(SafPk4Mount.PREF_DIRECT_TREE, report.ready() ? source.toString() : "").apply();
                            }
                            SetupDiagnostics.record(context.getFilesDir(),
                                "Direct SAF verification complete: ready=" + report.ready() + ", findings=" + report.issues.size(), null);
                        } else {
                            fellBackFromDirectSaf = true;
                            if (prefs != null) prefs.edit().putString(SafPk4Mount.PREF_DIRECT_TREE, "").apply();
                            SetupDiagnostics.record(context.getFilesDir(),
                                "Direct SAF unavailable (" + direct.fallbackReason + "); falling back to verified copy", null);
                        }
                    } else if (prefs != null) {
                        prefs.edit().putString(SafPk4Mount.PREF_DIRECT_TREE, "").apply();
                    }
                    if (report == null) {
                        report = RetailImport.run(input, storage.retailRoot, expected, new RetailImport.Storage(),
                            (phase, name, completed, files, bytes, total) ->
                                progress.update(importPhase(phase), name, completed, files, bytes, total)).report;
                    }
                } finally { documents = null; }
            } else {
                String savedDirect = prefs == null ? "" : prefs.getString(SafPk4Mount.PREF_DIRECT_TREE, "");
                if (savedDirect != null && !savedDirect.isEmpty()) {
                    try (DocumentSource input = new DocumentSource(context.getContentResolver(), Uri.parse(savedDirect))) {
                        documents = input;
                        SafPk4Mount.VerifyOutcome direct = SafPk4Mount.verifyInPlace(
                            input, expected, SafPk4Mount.ANDROID_PROBE,
                            (phase, name, completed, files, bytes, total) ->
                                progress.update(phase == RetailData.Phase.INSPECTING ? SetupTask.Phase.CHECKING_DATA :
                                                SetupTask.Phase.VERIFYING_DATA, name, completed, files, bytes, total));
                        if (direct.supported) {
                            usedDirectSaf = true;
                            report = direct.report;
                        } else {
                            throw new RetailImport.Failure(RetailImport.Code.SOURCE_UNAVAILABLE, "", null);
                        }
                    } finally { documents = null; }
                } else {
                    report = RetailData.scan(new File(storage.retailRoot, "q4base"), expected, (phase, name, completed, files, bytes, total) ->
                        progress.update(phase == RetailData.Phase.INSPECTING ? SetupTask.Phase.CHECKING_DATA :
                                        SetupTask.Phase.VERIFYING_DATA, name, completed, files, bytes, total));
                }
            }
            if (report.ready()) {
                PackageStorage.extract(context.getAssets(), storage.packageRoot, (phase, name, bytes, total) ->
                    progress.update(phase == PackageStorage.Phase.COPYING ? SetupTask.Phase.COPYING_PACKAGE :
                                    SetupTask.Phase.CHECKING_PACKAGE, name, 0, 0, bytes, total));
            }
            if (progress.cancelled()) throw new InterruptedIOException("Setup cancelled");
            SetupDiagnostics.record(context.getFilesDir(), "Data check complete: ready=" + report.ready() + ", findings=" + report.issues.size(), null);
            for (RetailData.Issue issue : report.issues)
                SetupDiagnostics.record(context.getFilesDir(), "Data finding: " + issue.code + " " + issue.name, null);
            return report;
        } catch (InterruptedIOException cancelled) {
            SetupDiagnostics.record(context.getFilesDir(), "Setup cancelled", null);
            throw cancelled;
        } catch (Exception error) {
            SetupDiagnostics.record(context.getFilesDir(), "Setup operation failed", error);
            android.util.Log.e("openQ4", "Setup operation failed", error);
            throw error;
        } finally { StorageSession.INSTANCE.endSetup(owner); }
    }

    private static SetupTask.Phase importPhase(RetailImport.Phase phase) {
        switch (phase) {
            case CHECKING_EXISTING: return SetupTask.Phase.CHECKING_EXISTING;
            case COPYING: return SetupTask.Phase.COPYING_DATA;
            case VERIFYING: return SetupTask.Phase.VERIFYING_DATA;
            default: return SetupTask.Phase.CHECKING_DATA;
        }
    }

    @Override
    public void cancel() throws IOException {
        DocumentSource current = documents;
        if (current != null) current.close();
    }
}
