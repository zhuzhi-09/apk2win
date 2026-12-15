package com.wkernel.host;

import android.app.Activity;
import android.app.ActivityThread;
import android.app.Instrumentation;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ActivityInfo;
import android.content.pm.PackageInfo;
import android.content.pm.ResolveInfo;
import android.os.Bundle;
import android.os.IBinder;
import android.os.UserHandle;

import java.lang.reflect.Field;
import java.lang.reflect.Modifier;

/**
 * The process's Instrumentation (every startActivity goes through it). Starts of the app's
 * own activities stay in this process: WkHost keeps them on its activity stack. Others go
 * to the (fake) activity manager as before, which starts other apps as processes.
 */
final class WkInstrumentation extends Instrumentation {

    /** Replaces the ActivityThread's Instrumentation with one of these (same state). */
    static Instrumentation install(Object activityThread, Instrumentation orig) {
        WkInstrumentation w = new WkInstrumentation();
        try {
            for (Field f : Instrumentation.class.getDeclaredFields()) {
                if (Modifier.isStatic(f.getModifiers())) continue;
                f.setAccessible(true);
                f.set(w, f.get(orig));
            }
            Field m = ActivityThread.class.getDeclaredField("mInstrumentation");
            m.setAccessible(true);
            m.set(activityThread, w);
            return w;
        } catch (Throwable t) {
            System.err.println("[wkhost] warn Instrumentation: " + t);
            return orig;
        }
    }

    /** The app's own activity this intent starts, or null. */
    private static ActivityInfo ownActivity(Context who, Intent intent) {
        PackageInfo pi = FakeServices.sPackageInfo;
        if (pi == null || pi.activities == null) return null;
        ComponentName cn = intent.getComponent();
        if (cn == null) {
            if (intent.getPackage() != null && !pi.packageName.equals(intent.getPackage())) return null;
            try {
                ResolveInfo ri = who.getPackageManager().resolveActivity(intent, 0);
                if (ri != null && ri.activityInfo != null) {
                    cn = new ComponentName(ri.activityInfo.packageName, ri.activityInfo.name);
                }
            } catch (Throwable ignored) {}
            if (cn == null) return null;
        }
        if (!pi.packageName.equals(cn.getPackageName())) return null;
        String name = cn.getClassName();
        if (name.startsWith(".")) name = pi.packageName + name;
        for (ActivityInfo a : pi.activities) {
            String an = a.name.startsWith(".") ? pi.packageName + a.name : a.name;
            if (an.equals(name)) {
                if (a.applicationInfo == null) a.applicationInfo = pi.applicationInfo;
                return a;
            }
        }
        return null;
    }

    /** True if handled here. */
    private static boolean startOwn(Context who, final Intent intent, final Activity resultTo,
            final String resultWho, final int requestCode) {
        final ActivityInfo info = ownActivity(who, intent);
        if (info == null || WkHost.sMainHandler == null) return false;
        // A copy, like the one the target would get through binder.
        final Intent copy = new Intent(intent);
        copy.setComponent(new ComponentName(info.packageName, info.name));
        WkHost.sPendingStarts.incrementAndGet();
        WkHost.sMainHandler.post(new Runnable() {
            @Override
            public void run() {
                try {
                    WkHost.startOwnActivity(info, copy, resultTo, resultWho, requestCode);
                } finally {
                    WkHost.sPendingStarts.decrementAndGet();
                }
            }
        });
        return true;
    }

    /** startActivities: handled here only if every intent is one of the app's own. */
    private static boolean startOwnAll(Context who, Intent[] intents, Activity target) {
        if (intents == null || intents.length == 0 || WkHost.sMainHandler == null) return false;
        for (Intent i : intents) {
            if (ownActivity(who, i) == null) return false;
        }
        for (Intent i : intents) {
            startOwn(who, i, target, null, -1);
        }
        return true;
    }

    @Override
    public void execStartActivities(Context who, IBinder contextThread, IBinder token,
            Activity target, Intent[] intents, Bundle options) {
        if (startOwnAll(who, intents, target)) return;
        super.execStartActivities(who, contextThread, token, target, intents, options);
    }

    @Override
    public int execStartActivitiesAsUser(Context who, IBinder contextThread, IBinder token,
            Activity target, Intent[] intents, Bundle options, int userId) {
        if (startOwnAll(who, intents, target)) return 0; // START_SUCCESS
        return super.execStartActivitiesAsUser(who, contextThread, token, target, intents, options, userId);
    }

    @Override
    public ActivityResult execStartActivity(Context who, IBinder contextThread, IBinder token,
            Activity target, Intent intent, int requestCode, Bundle options) {
        if (startOwn(who, intent, target, null, requestCode)) return null;
        return super.execStartActivity(who, contextThread, token, target, intent, requestCode, options);
    }

    @Override
    public ActivityResult execStartActivity(Context who, IBinder contextThread, IBinder token,
            String target, Intent intent, int requestCode, Bundle options) {
        Activity a = who instanceof Activity ? (Activity) who : null;
        if (startOwn(who, intent, a, target, requestCode)) return null;
        return super.execStartActivity(who, contextThread, token, target, intent, requestCode, options);
    }

    @Override
    public ActivityResult execStartActivity(Context who, IBinder contextThread, IBinder token,
            String resultWho, Intent intent, int requestCode, Bundle options, UserHandle user) {
        Activity a = who instanceof Activity ? (Activity) who : null;
        if (startOwn(who, intent, a, resultWho, requestCode)) return null;
        return super.execStartActivity(who, contextThread, token, resultWho, intent, requestCode,
                options, user);
    }
}
