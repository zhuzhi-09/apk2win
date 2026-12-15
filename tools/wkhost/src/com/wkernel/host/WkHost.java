package com.wkernel.host;

import android.app.Activity;
import android.app.Application;
import android.app.Instrumentation;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ActivityInfo;
import android.content.pm.ApplicationInfo;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.content.pm.ProviderInfo;
import android.content.res.Configuration;
import android.content.res.Resources;
import android.content.res.TypedArray;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Rect;
import android.graphics.HardwareRenderer;
import android.graphics.RecordingCanvas;
import android.graphics.RenderNode;
import android.graphics.SurfaceTexture;
import android.os.Binder;
import android.os.Bundle;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.os.Process;
import android.os.SystemClock;
import android.view.Gravity;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.Surface;
import android.view.View;
import android.view.ViewGroup;
import android.view.ViewTreeObserver;
import android.view.WindowManager;

import java.util.ArrayList;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.lang.reflect.Field;
import java.lang.reflect.InvocationHandler;
import java.lang.reflect.Method;
import java.lang.reflect.Proxy;
import java.nio.ByteBuffer;
import java.util.Arrays;
import java.util.List;

/**
 * Boots an APK's launcher Activity using the real Android 11 framework inside wkernel
 * (without system_server), draws its decor View tree via Skia into /dev/wkfb, and
 * feeds /dev/wkfb pointer events back as MotionEvents.
 */
public final class WkHost {
    private static final String FB_DEV = "/dev/wkfb";
    private static final int EVT_DOWN = 0;
    private static final int EVT_MOVE = 1;
    private static final int EVT_UP = 2;
    private static final int EVT_KEY_DOWN = 3;
    private static final int EVT_CLOSE = 4;
    private static final int EVT_KEY_UP = 5;
    private static final int EVT_RESUME = 6;

    private static volatile boolean sNeedsFrame = true;

    // Frame statistics after the first ten frames: one summary line per 2 s with frames.
    private static long sStatStart = 0;
    private static int sStatFrames = 0;
    private static long sStatTotal = 0;
    private static long sStatMax = 0;

    private static void noteFrameTime(long ms) {
        long now = SystemClock.uptimeMillis();
        if (sStatFrames == 0) sStatStart = now;
        sStatFrames++;
        sStatTotal += ms;
        sStatMax = Math.max(sStatMax, ms);
        if (now - sStatStart >= 2000) {
            if (sFrameNum > 10) {
                System.out.println("[wkhost] gpu frames: " + sStatFrames + " in " + (now - sStatStart)
                        + " ms, avg " + (sStatTotal / sStatFrames) + " ms, max " + sStatMax + " ms");
            }
            sStatFrames = 0;
            sStatTotal = 0;
            sStatMax = 0;
        }
    }
    private static volatile View sDecor;
    private static int sFrameNum = 0;
    private static boolean sUseGpu = false;
    private static SurfaceTexture sGpuTex;
    private static Surface sGpuSurface;
    private static HardwareRenderer sHwRenderer;
    private static RenderNode sRootNode;

    /** Set when this process was restored from a zygote snapshot (see {@link #zygote}). */
    private static boolean sPreinit = false;
    private static Object sAt;
    private static Instrumentation sInstr;
    private static Object sLoadedApk;
    private static Application sApp;
    static volatile Handler sMainHandler;
    /** The app's activities, the one on screen last (one task). */
    private static final ArrayList<ActivityRecord> sStack = new ArrayList<ActivityRecord>();

    static final class ActivityRecord {
        Activity activity;
        View decor;
        ActivityInfo info;
        Intent intent;
        IBinder token;
        /** Who gets the result (startActivityForResult), and for which request. */
        Activity resultTo;
        String resultWho;
        int requestCode = -1;
        /** The window lets the one below show through (translucent or floating, e.g. a dialog). */
        boolean translucent;
        boolean floating;
        boolean stopped;
        boolean noHistory;
        /** Where a floating window sits on the screen. */
        int x;
        int y;
        /** State saved when it was last stopped. */
        Bundle saved;
        /** Results ({who, requestCode, resultCode, data}) handed over before it resumes. */
        final ArrayList<Object[]> pendingResults = new ArrayList<Object[]>();
    }

    /** Starts posted by WkInstrumentation that have not run yet. */
    static final java.util.concurrent.atomic.AtomicInteger sPendingStarts =
            new java.util.concurrent.atomic.AtomicInteger();

    static ActivityRecord top() {
        return sStack.get(sStack.size() - 1);
    }

    /** Whether this activity token is the root (bottom) of the app's task; true if unknown. */
    static boolean isRootToken(IBinder token) {
        for (int i = 0; i < sStack.size(); i++) {
            if (sStack.get(i).token == token) return i == 0;
        }
        return true;
    }
    private static Context sSysCtx;

    /** {@code prctl} option ('WSNP') that asks wkernel to snapshot this process. */
    private static final int PR_WK_SNAPSHOT = 0x57534E50;

    public static void main(String[] args) {
        if (args.length >= 1 && "--npe-test".equals(args[0])) {
            npeTest();
            return;
        }
        if (args.length >= 1 && "--zygote".equals(args[0])) {
            args = zygote(args);
        }
        startStackDumper();
        if (new java.io.File("/data/local/tmp/wkhost.npetest").exists()) {
            npeTest();
        }
        if (args.length >= 1 && "--system".equals(args[0])) {
            systemProcess(args);
            return;
        }
        if (args.length < 1) {
            System.err.println("Usage: WkHost <apkPath> [--activity <cls>] [--size WxH] [--density dpi] [--gpu|--software]");
            System.err.println("       WkHost --zygote [--size WxH] [--density dpi]");
            System.exit(1);
        }

        String apkPath = args[0];
        String activityOverride = null;
        int w = 540;
        int h = 960;
        int dpi = 240;
        boolean remote = false;

        for (int i = 1; i < args.length; i++) {
            String arg = args[i];
            if ("--activity".equals(arg) && i + 1 < args.length) {
                activityOverride = args[++i];
            } else if ("--size".equals(arg) && i + 1 < args.length) {
                String[] parts = args[++i].toLowerCase().split("x");
                if (parts.length == 2) {
                    w = Integer.parseInt(parts[0]);
                    h = Integer.parseInt(parts[1]);
                }
            } else if ("--density".equals(arg) && i + 1 < args.length) {
                dpi = Integer.parseInt(args[++i]);
            } else if ("--gpu".equals(arg)) {
                sUseGpu = true;
            } else if ("--software".equals(arg)) {
                sUseGpu = false;
            } else if ("--remote".equals(arg)) {
                remote = true;
            }
        }

        final int width = w;
        final int height = h;

        if (!sPreinit) {
            commonInit(width, height, dpi);
        }
        if (remote) {
            FakeServices.useRemote();
        }

        try {
            long ssStart = SystemClock.uptimeMillis();
            Class<?> ssCls = Class.forName("android.view.SurfaceSession");
            Object ss = ssCls.getConstructor().newInstance();
            long ssMs = SystemClock.uptimeMillis() - ssStart;
            System.out.println("[wkhost] SurfaceSession ok in " + ssMs + " ms (" + ss + ")");
        } catch (Throwable t) {
            fail("2 (SurfaceSession self-test)", t);
        }

        Object at = sAt;
        Instrumentation instr = sInstr;
        Context sysCtx = sSysCtx;
        PackageInfo pi = null;
        ApplicationInfo ai = null;
        ActivityInfo actInfo = null;
        try {
            System.err.println("[wkhost] 3c getPackageArchiveInfo " + apkPath);
            pi = parseApk(sysCtx, apkPath);
            ai = pi.applicationInfo;
            String pkg = ai.packageName;
            ai.uid = Process.myUid();
            ai.enabled = true;

            ensureDirs(ai.dataDir);
            ensureDirs("/data/user/0/" + pkg);
            ensureDirs("/data/user_de/0/" + pkg);
            ensureDirs(ai.nativeLibraryDir);

            if (activityOverride == null) {
                activityOverride = findActivity(apkPath, Intent.CATEGORY_LAUNCHER);
            }
            actInfo = selectActivity(pi, activityOverride);
            if (actInfo == null) {
                throw new RuntimeException("No activity found in APK " + apkPath);
            }
            if (actInfo.applicationInfo == null) {
                actInfo.applicationInfo = ai;
            }
            FakeServices.registerPackage(pi, ai, actInfo);
        } catch (Throwable t) {
            fail("3 (ActivityThread & parse APK)", t);
        }

        Object loadedApk = null;
        Application app = null;
        try {
            System.err.println("[wkhost] 4a LoadedApk");
            Class<?> ciCls = Class.forName("android.content.res.CompatibilityInfo");
            Field defCompat = ciCls.getField("DEFAULT_COMPATIBILITY_INFO");
            Object compatInfo = defCompat.get(null);

            Method getPkgInfoM = at.getClass().getDeclaredMethod(
                    "getPackageInfoNoCheck", ApplicationInfo.class, ciCls);
            getPkgInfoM.setAccessible(true);
            loadedApk = getPkgInfoM.invoke(at, ai, compatInfo);
            setBoundApplication(at, ai, loadedApk);

            System.err.println("[wkhost] 4b makeApplication");
            Method makeAppM = loadedApk.getClass().getDeclaredMethod(
                    "makeApplication", boolean.class, Instrumentation.class);
            makeAppM.setAccessible(true);
            app = (Application) makeAppM.invoke(loadedApk, Boolean.FALSE, instr);
            setupShaderDiskCache(app);

            if (pi.providers != null && pi.providers.length > 0) {
                for (ProviderInfo pInfo : pi.providers) {
                    if (pInfo != null) {
                        pInfo.applicationInfo = ai;
                        if (pInfo.processName == null) {
                            pInfo.processName = ai.packageName;
                        }
                    }
                }
                try {
                    Method icpM = null;
                    for (Method m : at.getClass().getDeclaredMethods()) {
                        if ("installContentProviders".equals(m.getName()) && m.getParameterTypes().length == 2) {
                            icpM = m;
                            break;
                        }
                    }
                    if (icpM != null) {
                        icpM.setAccessible(true);
                        icpM.invoke(at, app, Arrays.asList(pi.providers));
                        System.err.println("[wkhost] 4c installContentProviders (" + pi.providers.length + ")");
                    }
                } catch (Throwable pt) {
                    Throwable cause = pt.getCause() != null ? pt.getCause() : pt;
                    System.err.println("[wkhost] warn installContentProviders: " + cause);
                }
            }

            FakeServices.setConfig(app.getResources().getConfiguration());
        } catch (Throwable t) {
            fail("4 (LoadedApk & Application)", t);
        }

        sLoadedApk = loadedApk;
        sApp = app;
        final ActivityRecord root;
        try {
            String clsName = actInfo.name;
            if (clsName.startsWith(".")) {
                clsName = pi.packageName + clsName;
            }
            Intent intent = new Intent(Intent.ACTION_MAIN);
            intent.addCategory(Intent.CATEGORY_LAUNCHER);
            intent.setComponent(new ComponentName(pi.packageName, clsName));
            root = createActivity(actInfo, intent, null, null);
            root.noHistory = (actInfo.flags & ActivityInfo.FLAG_NO_HISTORY) != 0;
        } catch (Throwable t) {
            fail("5 (Activity lifecycle)", t);
            return;
        }
        sStack.add(root);
        sDecor = root.decor;

        if (sUseGpu) {
            try {
                try {
                    Method disVsync = HardwareRenderer.class.getDeclaredMethod("disableVsync");
                    disVsync.setAccessible(true);
                    disVsync.invoke(null);
                } catch (Throwable vt) {
                    System.err.println("[wkhost] warn HardwareRenderer.disableVsync: " + vt);
                }
                sGpuTex = new SurfaceTexture(0);
                sGpuTex.setDefaultBufferSize(width, height);
                sGpuSurface = new Surface(sGpuTex);
                sHwRenderer = new HardwareRenderer();
                sHwRenderer.setName("wkhost");
                sHwRenderer.setOpaque(true);
                markScreenSurface(sGpuSurface);
                sHwRenderer.setSurface(sGpuSurface);
                sRootNode = createRootRenderNode(sHwRenderer);
                sRootNode.setPosition(0, 0, width, height);
                sHwRenderer.setContentRoot(sRootNode);
                System.out.println("[wkhost] GPU HardwareRenderer initialized (" + width + "x" + height + ")");
            } catch (Throwable t) {
                System.err.println("[wkhost] GPU init failed, falling back to /dev/wkfb: " + t);
                t.printStackTrace(System.err);
                sHwRenderer = null;
                sRootNode = null;
                sGpuSurface = null;
                sGpuTex = null;
                sUseGpu = false;
            }
        }

        final FileOutputStream fbOut;
        final Bitmap bmp;
        final Canvas canvas;
        final byte[] wireBuf;
        final ByteBuffer pixBuf;
        if (!sUseGpu) {
            try {
                fbOut = new FileOutputStream(FB_DEV);
            } catch (Throwable t) {
                fail("6b (/dev/wkfb)", t);
                return;
            }
            bmp = Bitmap.createBitmap(width, height, Bitmap.Config.ARGB_8888);
            canvas = new Canvas(bmp);
            wireBuf = new byte[16 + width * height * 4];
            wireBuf[0] = 'W';
            wireBuf[1] = 'K';
            wireBuf[2] = 'F';
            wireBuf[3] = 'B';
            putU32(wireBuf, 4, width);
            putU32(wireBuf, 8, height);
            putU32(wireBuf, 12, 1);
            pixBuf = ByteBuffer.wrap(wireBuf, 16, width * height * 4).slice();
        } else {
            fbOut = null;
            bmp = null;
            canvas = null;
            wireBuf = null;
            pixBuf = null;
        }

        final Handler mainHandler = new Handler(Looper.getMainLooper());
        sMainHandler = mainHandler;
        installRelaunchHook();
        final Runnable renderTick = new Runnable() {
            @Override
            public void run() {
                final long tickStart = SystemClock.uptimeMillis();
                reapFinished();
                final int first = firstVisible();
                boolean need = sNeedsFrame;
                for (int i = first; i < sStack.size() && !need; i++) {
                    need = sStack.get(i).decor.isLayoutRequested();
                }
                if (need) {
                    sNeedsFrame = false;
                    try {
                        if (sUseGpu) {
                            long t0 = SystemClock.uptimeMillis();
                            for (int i = first; i < sStack.size(); i++) {
                                layoutRecord(sStack.get(i), width, height);
                            }
                            sRootNode.setPosition(0, 0, width, height);
                            RecordingCanvas rc = sRootNode.beginRecording(width, height);
                            try {
                                rc.drawColor(Color.WHITE);
                                for (int i = first; i < sStack.size(); i++) {
                                    drawRecord(rc, sStack.get(i));
                                }
                            } finally {
                                sRootNode.endRecording();
                            }
                            for (int i = first; i < sStack.size(); i++) {
                                dispatchOnDraw(sStack.get(i).decor);
                            }
                            long t1 = SystemClock.uptimeMillis();
                            int syncRes = sHwRenderer.createRenderRequest()
                                    .setWaitForPresent(true)
                                    .syncAndDraw();
                            long t2 = SystemClock.uptimeMillis();
                            sFrameNum++;
                            noteFrameTime(t2 - t0);
                            if (sFrameNum <= 10) {
                                System.out.println(
                                        "[wkhost] gpu frame #" + sFrameNum + " in " + (t2 - t0)
                                                + " ms (record=" + (t1 - t0)
                                                + " syncDraw=" + (t2 - t1)
                                                + " res=" + syncRes + ")");
                            }
                        } else {
                            long t0 = SystemClock.uptimeMillis();
                            for (int i = first; i < sStack.size(); i++) {
                                layoutRecord(sStack.get(i), width, height);
                            }
                            bmp.eraseColor(Color.WHITE);
                            for (int i = first; i < sStack.size(); i++) {
                                drawRecord(canvas, sStack.get(i));
                            }
                            long t1 = SystemClock.uptimeMillis();
                            pixBuf.rewind();
                            bmp.copyPixelsToBuffer(pixBuf);
                            long t2 = SystemClock.uptimeMillis();
                            fbOut.write(wireBuf);
                            long t3 = SystemClock.uptimeMillis();
                            sFrameNum++;
                            if (sFrameNum <= 10) {
                                System.out.println(
                                        "[wkhost] frame #" + sFrameNum + " in " + (t3 - t0)
                                                + " ms (draw=" + (t1 - t0)
                                                + " copy=" + (t2 - t1)
                                                + " write=" + (t3 - t2) + ")");
                            }
                        }
                    } catch (Throwable t) {
                        System.err.println("[wkhost] render error: " + t);
                        t.printStackTrace(System.err);
                    }
                }
                // A steady ~60 Hz cadence: the next tick 16 ms after this one started, not
                // 16 ms after it finished (that halved the frame rate while scrolling).
                long spent = SystemClock.uptimeMillis() - tickStart;
                mainHandler.postDelayed(this, Math.max(1, 16 - spent));
            }
        };
        mainHandler.post(renderTick);

        // Force periodic redraws over the first 5s so async background updates flush without VSync.
        for (int k = 1; k <= 10; k++) {
            mainHandler.postDelayed(new Runnable() {
                @Override
                public void run() {
                    sNeedsFrame = true;
                }
            }, k * 500L);
        }

        startInputThread(mainHandler);
        Looper.loop();
    }

    /**
     * Creates an activity of the app and takes it to resumed and visible, the way
     * ActivityThread.handleLaunchActivity + handleResumeActivity would.
     */
    private static ActivityRecord createActivity(ActivityInfo actInfo, Intent intent, Bundle saved,
            Object lastNonConfig) throws Exception {
        Object at = sAt;
        Instrumentation instr = sInstr;
        Object loadedApk = sLoadedApk;
        Application app = sApp;
        String clsName = actInfo.targetActivity != null ? actInfo.targetActivity : actInfo.name;
        if (clsName.startsWith(".")) {
            clsName = actInfo.packageName + clsName;
        }
        final Activity activity;
        IBinder token = new Binder();
        Class<?> ctxImplCls = Class.forName("android.app.ContextImpl");
        Method createActCtxM = null;
        for (Method m : ctxImplCls.getDeclaredMethods()) {
            if ("createActivityContext".equals(m.getName())) {
                createActCtxM = m;
                break;
            }
        }
        if (createActCtxM == null) {
            throw new NoSuchMethodException("ContextImpl.createActivityContext");
        }
        System.err.println("[wkhost] 5a createActivityContext " + clsName);
        createActCtxM.setAccessible(true);
        Object ctx = createActCtxM.invoke(
                null, at, loadedApk, actInfo, token, Integer.valueOf(0), FakeServices.getConfig());

        ClassLoader appCl = (ClassLoader) loadedApk.getClass().getMethod("getClassLoader").invoke(loadedApk);
        intent.setExtrasClassLoader(appCl);
        activity = instr.newActivity(appCl, clsName, intent);

        System.err.println("[wkhost] 5b attach");
        Method attachM = findBestAttach(Activity.class);
        attachM.setAccessible(true);
        CharSequence label = actInfo.loadLabel(app.getPackageManager());
        invokeTypeDrivenAttach(attachM, activity, ctx, at, instr, token,
                0, FakeServices.getConfig(), app, intent, actInfo, label, lastNonConfig);

        Method setOuterM = ctxImplCls.getDeclaredMethod("setOuterContext", Context.class);
        setOuterM.setAccessible(true);
        setOuterM.invoke(ctx, activity);

        int themeRes = actInfo.getThemeResource();
        if (themeRes != 0) {
            activity.setTheme(themeRes);
        }

        System.err.println("[wkhost] 5c onCreate");
        instr.callActivityOnCreate(activity, saved);

        System.err.println("[wkhost] 5d start/resume");

        if (!invokeIfPresent(activity, "performStart", "wkhost")) {
            instr.callActivityOnStart(activity);
        }
        if (saved != null) {
            instr.callActivityOnRestoreInstanceState(activity, saved);
        }
        try {
            instr.callActivityOnPostCreate(activity, saved);
        } catch (Throwable t) {
            System.err.println("[wkhost] warn onPostCreate: " + t);
        }

        if (!invokeIfPresent(activity, "performResume", Boolean.FALSE, "wkhost")) {
            instr.callActivityOnResume(activity);
        }

        WindowManager.LayoutParams lp = activity.getWindow().getAttributes();
        lp.type = WindowManager.LayoutParams.TYPE_BASE_APPLICATION;
        try {
            Field inFeat = lp.getClass().getField("inputFeatures");
            int cur = inFeat.getInt(lp);
            if (!FakeServices.sRemote) {
                inFeat.setInt(lp, cur | 0x2); // INPUT_FEATURE_NO_INPUT_CHANNEL
            }
        } catch (Throwable ignored) {}
        activity.getWindow().setAttributes(lp);

        System.err.println("[wkhost] 6a makeVisible");
        View decor = activity.getWindow().getDecorView();
        setHiddenField(activity, "mDecor", decor);
        Method makeVisM = Activity.class.getDeclaredMethod("makeVisible");
        makeVisM.setAccessible(true);
        makeVisM.invoke(activity);

        decor.getViewTreeObserver().addOnPreDrawListener(new ViewTreeObserver.OnPreDrawListener() {
            @Override
            public boolean onPreDraw() {
                sNeedsFrame = true;
                return true;
            }
        });
        decor.getViewTreeObserver().addOnGlobalLayoutListener(new ViewTreeObserver.OnGlobalLayoutListener() {
            @Override
            public void onGlobalLayout() {
                sNeedsFrame = true;
            }
        });
        ActivityRecord r = new ActivityRecord();
        r.activity = activity;
        r.decor = decor;
        r.info = actInfo;
        r.intent = intent;
        r.token = token;
        r.floating = activity.getWindow().isFloating();
        TypedArray ta = activity.getTheme().obtainStyledAttributes(new int[] {
                android.R.attr.windowIsFloating, android.R.attr.windowIsTranslucent });
        r.translucent = r.floating || ta.getBoolean(1, false);
        ta.recycle();
        if (r.translucent) {
            System.out.println("[wkhost] " + clsName + " is " + (r.floating ? "floating" : "translucent"));
        }
        return r;
    }

    private static int indexOf(Activity a) {
        for (int i = sStack.size() - 1; i >= 0; i--) {
            if (sStack.get(i).activity == a) return i;
        }
        return -1;
    }

    private static String className(ActivityInfo info) {
        String n = info.name;
        return n.startsWith(".") ? info.packageName + n : n;
    }

    /** The topmost record of this activity class, or -1. */
    private static int indexOf(ActivityInfo info) {
        String n = className(info);
        for (int i = sStack.size() - 1; i >= 0; i--) {
            if (className(sStack.get(i).info).equals(n)) return i;
        }
        return -1;
    }

    /** The lowest record that can be seen: everything above it lets it show through. */
    private static int firstVisible() {
        int i = sStack.size() - 1;
        while (i > 0 && sStack.get(i).translucent) i--;
        return i;
    }

    private static void pause(ActivityRecord r) {
        if (r.activity.isResumed()) {
            invokeIfPresent(r.activity, "performPause");
        }
    }

    private static void stop(ActivityRecord r) {
        if (r.stopped) return;
        pause(r);
        invokeIfPresent(r.activity, "performStop", Boolean.FALSE, "wkhost");
        r.stopped = true;
        if (!r.activity.isFinishing()) {
            // Since P the state is saved after onStop.
            try {
                Bundle b = new Bundle();
                sInstr.callActivityOnSaveInstanceState(r.activity, b);
                r.saved = b;
            } catch (Throwable t) {
                System.err.println("[wkhost] warn onSaveInstanceState: " + t);
            }
        }
    }

    private static void queueResult(Activity to, String who, int requestCode, int resultCode, Intent data) {
        int i = indexOf(to);
        if (i < 0) return;
        sStack.get(i).pendingResults.add(new Object[] {
                who, Integer.valueOf(requestCode), Integer.valueOf(resultCode), data });
    }

    /** Takes a record off the stack and destroys it; its result goes to whoever asked. */
    private static void removeRecord(int idx) {
        ActivityRecord r = sStack.remove(idx);
        System.out.println("[wkhost] activity destroyed: " + r.activity.getComponentName().flattenToShortString());
        stop(r);
        invokeIfPresent(r.activity, "performDestroy");
        try {
            r.activity.getWindowManager().removeViewImmediate(r.decor);
        } catch (Throwable t) {
            System.err.println("[wkhost] warn removeView: " + t);
        }
        if (r.resultTo != null && r.requestCode >= 0) {
            int code;
            Intent data;
            try {
                Field cf = Activity.class.getDeclaredField("mResultCode");
                cf.setAccessible(true);
                code = cf.getInt(r.activity);
                Field f = Activity.class.getDeclaredField("mResultData");
                f.setAccessible(true);
                data = (Intent) f.get(r.activity);
            } catch (Throwable t) {
                code = Activity.RESULT_CANCELED;
                data = null;
            }
            queueResult(r.resultTo, r.resultWho, r.requestCode, code, data);
        }
    }

    /**
     * Brings every record to the state the stack calls for, like the activity manager's
     * visibility pass: hidden ones stopped, visible ones under the top started but paused,
     * the top resumed (after it has had its pending results). With none left the app is
     * done and the screen goes back to the home app.
     */
    private static void applyLifecycle() {
        if (sStack.isEmpty()) {
            System.out.println("[wkhost] last activity finished, exiting");
            System.exit(0);
        }
        int topIdx = sStack.size() - 1;
        int first = firstVisible();
        for (int i = 0; i < first; i++) {
            stop(sStack.get(i));
        }
        for (int i = first; i <= topIdx; i++) {
            ActivityRecord r = sStack.get(i);
            if (r.stopped) {
                invokeIfPresent(r.activity, "performRestart", Boolean.TRUE, "wkhost");
                r.stopped = false;
                r.decor.requestLayout();
                r.decor.invalidate();
            }
            if (i < topIdx) pause(r);
        }
        ActivityRecord t = sStack.get(topIdx);
        if (!t.pendingResults.isEmpty()) {
            pause(t);
            for (Object[] res : t.pendingResults) {
                deliverResult(t.activity, (String) res[0], (Integer) res[1], (Integer) res[2], (Intent) res[3]);
            }
            t.pendingResults.clear();
        }
        if (!t.activity.isResumed()) {
            invokeIfPresent(t.activity, "performResume", Boolean.FALSE, "wkhost");
        }
        sDecor = t.decor;
        sNeedsFrame = true;
    }

    /** Takes finished activities (anywhere on the stack) off it. */
    private static void reapFinished() {
        boolean changed = false;
        for (int i = sStack.size() - 1; i >= 0; i--) {
            if (!sStack.get(i).activity.isFinishing()) continue;
            // "startActivity(next); finish();" - keep the process while next is on its way.
            if (sStack.size() == 1 && sPendingStarts.get() > 0) continue;
            System.out.println("[wkhost] activity finished: "
                    + sStack.get(i).activity.getComponentName().flattenToShortString());
            removeRecord(i);
            changed = true;
        }
        if (changed) applyLifecycle();
    }

    /**
     * startActivity for one of the app's own activities: it runs in this process, in the
     * app's one task, following its launch mode and the intent's flags.
     */
    static void startOwnActivity(ActivityInfo info, Intent intent, Activity resultTo,
            String resultWho, int requestCode) {
        int flags = intent.getFlags();
        System.out.println("[wkhost] start activity " + intent.getComponent().flattenToShortString()
                + (requestCode >= 0 ? " for result " + requestCode : "")
                + (flags != 0 ? " flags=0x" + Integer.toHexString(flags) : ""));
        int ci = resultTo != null ? indexOf(resultTo) : -1;
        if ((flags & Intent.FLAG_ACTIVITY_FORWARD_RESULT) != 0 && ci >= 0 && requestCode < 0) {
            ActivityRecord caller = sStack.get(ci);
            resultTo = caller.resultTo;
            resultWho = caller.resultWho;
            requestCode = caller.requestCode;
            caller.resultTo = null;
            caller.requestCode = -1;
        }
        int mode = info.launchMode;
        boolean singleTop = mode == ActivityInfo.LAUNCH_SINGLE_TOP
                || (flags & Intent.FLAG_ACTIVITY_SINGLE_TOP) != 0;
        boolean singleTask = mode == ActivityInfo.LAUNCH_SINGLE_TASK
                || mode == ActivityInfo.LAUNCH_SINGLE_INSTANCE;
        ActivityRecord reuse = null;
        if ((flags & Intent.FLAG_ACTIVITY_NEW_TASK) != 0 && (flags & Intent.FLAG_ACTIVITY_CLEAR_TASK) != 0) {
            while (!sStack.isEmpty()) removeRecord(sStack.size() - 1);
        } else {
            int idx = indexOf(info);
            if (idx >= 0 && (singleTask || (flags & Intent.FLAG_ACTIVITY_CLEAR_TOP) != 0)) {
                while (sStack.size() > idx + 1) removeRecord(sStack.size() - 1);
                if (singleTask || singleTop) {
                    reuse = sStack.get(idx);
                } else {
                    removeRecord(idx); // standard + CLEAR_TOP: a new instance replaces it
                }
            } else if (idx >= 0 && (flags & Intent.FLAG_ACTIVITY_REORDER_TO_FRONT) != 0) {
                reuse = sStack.remove(idx);
                sStack.add(reuse);
            } else if (singleTop && idx >= 0 && idx == sStack.size() - 1) {
                reuse = sStack.get(idx);
            }
        }
        if (reuse != null) {
            System.out.println("[wkhost] new intent for " + className(info));
            if (resultTo != null && requestCode >= 0) {
                queueResult(resultTo, resultWho, requestCode, Activity.RESULT_CANCELED, null);
            }
            pause(reuse);
            try {
                intent.setExtrasClassLoader(reuse.activity.getClassLoader());
                sInstr.callActivityOnNewIntent(reuse.activity, intent);
            } catch (Throwable t) {
                System.err.println("[wkhost] warn onNewIntent: " + t);
            }
            applyLifecycle();
            return;
        }
        ActivityRecord prev = sStack.isEmpty() ? null : top();
        if (prev != null) pause(prev);
        ActivityRecord r;
        try {
            r = createActivity(info, intent, null, null);
        } catch (Throwable t) {
            Throwable c = t instanceof java.lang.reflect.InvocationTargetException && t.getCause() != null
                    ? t.getCause() : t;
            System.err.println("[wkhost] start activity failed: " + c);
            c.printStackTrace(System.err);
            if (resultTo != null && requestCode >= 0) {
                queueResult(resultTo, resultWho, requestCode, Activity.RESULT_CANCELED, null);
            }
            applyLifecycle();
            return;
        }
        r.resultTo = resultTo;
        r.resultWho = resultWho;
        r.requestCode = requestCode;
        r.noHistory = (info.flags & ActivityInfo.FLAG_NO_HISTORY) != 0
                || (flags & Intent.FLAG_ACTIVITY_NO_HISTORY) != 0;
        sStack.add(r);
        if (prev != null && prev.noHistory && !r.translucent) {
            int pi = sStack.indexOf(prev);
            if (pi >= 0) {
                prev.activity.finish();
                removeRecord(pi);
            }
        }
        applyLifecycle();
    }

    /**
     * Activity.recreate() and other relaunches reach ActivityThread's H as RELAUNCH_ACTIVITY;
     * this process's activities are not in ActivityThread's table, so do them here: save
     * the state, destroy, create a new instance from that state in the same place.
     */
    private static void installRelaunchHook() {
        try {
            Field hf = sAt.getClass().getDeclaredField("mH");
            hf.setAccessible(true);
            Handler h = (Handler) hf.get(sAt);
            Field cf = Handler.class.getDeclaredField("mCallback");
            cf.setAccessible(true);
            final Handler.Callback prevCb = (Handler.Callback) cf.get(h);
            cf.set(h, new Handler.Callback() {
                @Override
                public boolean handleMessage(android.os.Message msg) {
                    if (msg.what == 160 /* H.RELAUNCH_ACTIVITY */ && msg.obj instanceof IBinder
                            && relaunch((IBinder) msg.obj)) {
                        return true;
                    }
                    return prevCb != null && prevCb.handleMessage(msg);
                }
            });
        } catch (Throwable t) {
            System.err.println("[wkhost] warn relaunch hook: " + t);
        }
    }

    private static boolean relaunch(IBinder token) {
        int idx = -1;
        for (int i = 0; i < sStack.size(); i++) {
            if (sStack.get(i).token == token) idx = i;
        }
        if (idx < 0) return false;
        ActivityRecord old = sStack.get(idx);
        System.out.println("[wkhost] relaunch " + className(old.info));
        setHiddenField(old.activity, "mChangingConfigurations", Boolean.TRUE);
        stop(old);
        Bundle state = old.saved;
        Object nonConfig = null;
        try {
            Method m = Activity.class.getDeclaredMethod("retainNonConfigurationInstances");
            m.setAccessible(true);
            nonConfig = m.invoke(old.activity);
        } catch (Throwable t) {
            System.err.println("[wkhost] warn retainNonConfigurationInstances: " + t);
        }
        invokeIfPresent(old.activity, "performDestroy");
        try {
            old.activity.getWindowManager().removeViewImmediate(old.decor);
        } catch (Throwable t) {
            System.err.println("[wkhost] warn removeView: " + t);
        }
        try {
            ActivityRecord r = createActivity(old.info, old.intent, state, nonConfig);
            r.resultTo = old.resultTo;
            r.resultWho = old.resultWho;
            r.requestCode = old.requestCode;
            r.noHistory = old.noHistory;
            r.pendingResults.addAll(old.pendingResults);
            for (ActivityRecord o : sStack) {
                if (o.resultTo == old.activity) o.resultTo = r.activity;
            }
            sStack.set(idx, r);
        } catch (Throwable t) {
            Throwable c = t instanceof java.lang.reflect.InvocationTargetException && t.getCause() != null
                    ? t.getCause() : t;
            System.err.println("[wkhost] relaunch failed: " + c);
            c.printStackTrace(System.err);
            sStack.remove(idx);
        }
        applyLifecycle();
        return true;
    }

    private static void deliverResult(Activity to, String who, int requestCode, int resultCode, Intent data) {
        System.out.println("[wkhost] result " + requestCode + " -> " + to.getComponentName().flattenToShortString()
                + " code=" + resultCode);
        try {
            if (data != null) data.setExtrasClassLoader(to.getClassLoader());
            Method m = Activity.class.getDeclaredMethod("dispatchActivityResult",
                    String.class, int.class, int.class, Intent.class, String.class);
            m.setAccessible(true);
            m.invoke(to, who, requestCode, resultCode, data, "wkhost");
        } catch (Throwable t) {
            System.err.println("[wkhost] warn activity result: " + t);
        }
    }

    /**
     * Measures and lays out a record's window: full screen, or for a floating one (a dialog)
     * its own size, placed by its gravity, the way the window manager would.
     */
    private static void layoutRecord(ActivityRecord r, int w, int h) {
        if (!r.floating) {
            ensureMeasuredAndLaidOut(r.decor, w, h);
            r.x = 0;
            r.y = 0;
            return;
        }
        View d = r.decor;
        WindowManager.LayoutParams lp = r.activity.getWindow().getAttributes();
        if (d.getWidth() == 0 || d.isLayoutRequested()) {
            int hSpec = rootSpec(lp.height, h);
            int wSpec = rootSpec(lp.width, w);
            if (lp.width == ViewGroup.LayoutParams.WRAP_CONTENT) {
                // ViewRootImpl.measureHierarchy: try the preferred dialog width first.
                int pref = 0;
                int id = Resources.getSystem().getIdentifier("config_prefDialogWidth", "dimen", "android");
                if (id != 0) pref = Resources.getSystem().getDimensionPixelSize(id);
                if (pref > 0 && pref < w) {
                    d.measure(View.MeasureSpec.makeMeasureSpec(pref, View.MeasureSpec.AT_MOST), hSpec);
                    if ((d.getMeasuredWidthAndState() & View.MEASURED_STATE_TOO_SMALL) == 0) {
                        wSpec = View.MeasureSpec.makeMeasureSpec(pref, View.MeasureSpec.AT_MOST);
                    }
                }
            }
            d.measure(wSpec, hSpec);
            d.layout(0, 0, d.getMeasuredWidth(), d.getMeasuredHeight());
        }
        // Placed by its gravity (ViewRootImpl may have laid it out itself).
        Rect out = new Rect();
        Gravity.apply(lp.gravity, d.getWidth(), d.getHeight(), new Rect(0, 0, w, h), lp.x, lp.y, out);
        if (out.left != r.x || out.top != r.y) {
            r.x = out.left;
            r.y = out.top;
            System.out.println("[wkhost] floating window " + d.getWidth() + "x" + d.getHeight()
                    + " at " + r.x + "," + r.y + " gravity=0x" + Integer.toHexString(lp.gravity));
        }
    }

    private static int rootSpec(int dim, int max) {
        if (dim == ViewGroup.LayoutParams.MATCH_PARENT) {
            return View.MeasureSpec.makeMeasureSpec(max, View.MeasureSpec.EXACTLY);
        }
        if (dim == ViewGroup.LayoutParams.WRAP_CONTENT) {
            return View.MeasureSpec.makeMeasureSpec(max, View.MeasureSpec.AT_MOST);
        }
        return View.MeasureSpec.makeMeasureSpec(Math.min(dim, max), View.MeasureSpec.EXACTLY);
    }

    private static void drawRecord(Canvas c, ActivityRecord r) {
        WindowManager.LayoutParams lp = r.activity.getWindow().getAttributes();
        if ((lp.flags & WindowManager.LayoutParams.FLAG_DIM_BEHIND) != 0 && lp.dimAmount > 0) {
            c.drawColor(Color.argb((int) (Math.min(1f, lp.dimAmount) * 255), 0, 0, 0));
        }
        int s = c.save();
        c.translate(r.x, r.y);
        r.decor.draw(c);
        c.restoreToCount(s);
    }

    private static void ensureMeasuredAndLaidOut(View decor, int w, int h) {
        if (decor.getWidth() != w || decor.getHeight() != h || decor.isLayoutRequested()) {
            int msW = View.MeasureSpec.makeMeasureSpec(w, View.MeasureSpec.EXACTLY);
            int msH = View.MeasureSpec.makeMeasureSpec(h, View.MeasureSpec.EXACTLY);
            decor.measure(msW, msH);
            decor.layout(0, 0, w, h);
        }
    }

    private static void startInputThread(final Handler mainHandler) {
        final Runnable scheduleRedraw = new Runnable() {
            @Override
            public void run() {
                sNeedsFrame = true;
            }
        };
        Thread th = new Thread(new Runnable() {
            private long downTime = 0;
            private final Object moveLock = new Object();
            private int moveX, moveY;
            private boolean movePending;

            /** Runs on the main thread. */
            private void dispatchTouch(int action, int x, int y) {
                long now = SystemClock.uptimeMillis();
                if (action == MotionEvent.ACTION_DOWN) {
                    downTime = now;
                }
                MotionEvent ev = MotionEvent.obtain(downTime, now, action, x, y, 0);
                ev.setSource(InputDevice.SOURCE_TOUCHSCREEN);
                if (action == MotionEvent.ACTION_DOWN || action == MotionEvent.ACTION_UP) {
                    System.out.println("[wkhost] touch action=" + action + " x=" + x + " y=" + y);
                }
                // A floating window (dialog) sits at (x, y); a touch
                // outside it lands out of its bounds, as on a device.
                ActivityRecord t = top();
                ev.offsetLocation(-t.x, -t.y);
                t.activity.dispatchTouchEvent(ev);
                ev.recycle();
                mainHandler.removeCallbacks(scheduleRedraw);
                mainHandler.post(scheduleRedraw);
            }

            @Override
            public void run() {
                byte[] rec = new byte[16];
                try (FileInputStream fis = new FileInputStream(FB_DEV)) {
                    while (true) {
                        int off = 0;
                        while (off < 16) {
                            int n = fis.read(rec, off, 16 - off);
                            if (n < 0) return;
                            off += n;
                        }
                        final int kind = (int) getU32(rec, 0);
                        final int x = (int) getU32(rec, 4);
                        final int y = (int) getU32(rec, 8);
                        final int code = (int) getU32(rec, 12);
                        if (kind == EVT_CLOSE) {
                            System.exit(0);
                            return;
                        }
                        if (kind == EVT_RESUME) {
                            // Back on screen (an app in front of us exited): draw again.
                            System.out.println("[wkhost] on screen again");
                            mainHandler.post(scheduleRedraw);
                            continue;
                        }
                        if (kind == EVT_KEY_DOWN || kind == EVT_KEY_UP) {
                            mainHandler.post(new Runnable() {
                                @Override
                                public void run() {
                                    long now = SystemClock.uptimeMillis();
                                    int act = kind == EVT_KEY_DOWN ? KeyEvent.ACTION_DOWN : KeyEvent.ACTION_UP;
                                    KeyEvent ev = new KeyEvent(now, now, act, code, 0, 0, -1, 0,
                                            KeyEvent.FLAG_FROM_SYSTEM, InputDevice.SOURCE_KEYBOARD);
                                    System.out.println("[wkhost] key action=" + act + " code=" + code);
                                    // A finished activity is taken off the stack by the
                                    // render tick.
                                    top().activity.dispatchKeyEvent(ev);
                                    mainHandler.removeCallbacks(scheduleRedraw);
                                    mainHandler.post(scheduleRedraw);
                                }
                            });
                            continue;
                        }
                        if (kind == EVT_MOVE) {
                            // Coalesce moves as Android's input batching does: while one is
                            // waiting for the main thread, later ones only update its position
                            // (one move per main-loop turn, not a backlog of stale ones).
                            synchronized (moveLock) {
                                moveX = x;
                                moveY = y;
                                if (movePending) continue;
                                movePending = true;
                            }
                            mainHandler.post(new Runnable() {
                                @Override
                                public void run() {
                                    int mx, my;
                                    synchronized (moveLock) {
                                        mx = moveX;
                                        my = moveY;
                                        movePending = false;
                                    }
                                    dispatchTouch(MotionEvent.ACTION_MOVE, mx, my);
                                }
                            });
                            continue;
                        }
                        final int action;
                        if (kind == EVT_DOWN) {
                            action = MotionEvent.ACTION_DOWN;
                        } else if (kind == EVT_MOVE) {
                            action = MotionEvent.ACTION_MOVE;
                        } else if (kind == EVT_UP) {
                            action = MotionEvent.ACTION_UP;
                        } else {
                            continue;
                        }
                        if (action == MotionEvent.ACTION_UP) {
                            // A pending move goes first (posted earlier, same queue).
                            synchronized (moveLock) {
                                movePending = false;
                            }
                        }
                        mainHandler.post(new Runnable() {
                            @Override
                            public void run() {
                                dispatchTouch(action, x, y);
                            }
                        });
                    }
                } catch (IOException e) {
                    System.err.println("[wkhost] input thread stopped: " + e);
                }
            }
        }, "wkfb-input");
        th.setDaemon(true);
        th.start();
    }

    private static RenderNode createRootRenderNode(final HardwareRenderer renderer) {
        try {
            Class<?> animHostCls = Class.forName("android.graphics.RenderNode$AnimationHost");
            Method regAnimTmp = null;
            try {
                regAnimTmp = HardwareRenderer.class.getDeclaredMethod("registerAnimatingRenderNode", RenderNode.class);
                regAnimTmp.setAccessible(true);
            } catch (Throwable ignored) {}
            Method regVecTmp = null;
            try {
                Class<?> vecCls = Class.forName("android.view.NativeVectorDrawableAnimator");
                regVecTmp = HardwareRenderer.class.getDeclaredMethod("registerVectorDrawableAnimator", vecCls);
                regVecTmp.setAccessible(true);
            } catch (Throwable ignored) {}
            final Method regAnimM = regAnimTmp;
            final Method regVecM = regVecTmp;
            Object animHost = Proxy.newProxyInstance(
                    WkHost.class.getClassLoader(),
                    new Class<?>[] { animHostCls },
                    new InvocationHandler() {
                        @Override
                        public Object invoke(Object proxy, Method method, Object[] args) throws Throwable {
                            String name = method.getName();
                            if ("isAttached".equals(name)) {
                                return Boolean.TRUE;
                            }
                            if ("registerAnimatingRenderNode".equals(name)) {
                                if (regAnimM != null && args != null && args.length > 0 && args[0] != null) {
                                    regAnimM.invoke(renderer, args[0]);
                                    sNeedsFrame = true;
                                }
                                return null;
                            }
                            if ("registerVectorDrawableAnimator".equals(name)) {
                                if (regVecM != null && args != null && args.length > 0 && args[0] != null) {
                                    regVecM.invoke(renderer, args[0]);
                                    sNeedsFrame = true;
                                }
                                return null;
                            }
                            return null;
                        }
                    });
            Method createM = RenderNode.class.getDeclaredMethod("create", String.class, animHostCls);
            createM.setAccessible(true);
            return (RenderNode) createM.invoke(null, "wkhost-root", animHost);
        } catch (Throwable t) {
            System.err.println("[wkhost] warn AnimationHost proxy: " + t);
            return new RenderNode("wkhost-root");
        }
    }

    /** Parses an APK into the PackageInfo the fake package manager hands out. */
    static PackageInfo parseApk(Context ctx, String apkPath) {
        PackageInfo pi = ctx.getPackageManager().getPackageArchiveInfo(
                apkPath,
                PackageManager.GET_ACTIVITIES
                        | PackageManager.GET_META_DATA
                        | PackageManager.GET_PROVIDERS
                        | PackageManager.GET_SERVICES);
        if (pi == null || pi.applicationInfo == null) {
            throw new RuntimeException("getPackageArchiveInfo returned null for " + apkPath);
        }
        ApplicationInfo ai = pi.applicationInfo;
        String pkg = ai.packageName;
        ai.sourceDir = apkPath;
        ai.publicSourceDir = apkPath;
        ai.dataDir = "/data/data/" + pkg;
        setHiddenField(ai, "credentialProtectedDataDir", "/data/user/0/" + pkg);
        setHiddenField(ai, "deviceProtectedDataDir", "/data/user_de/0/" + pkg);
        ai.nativeLibraryDir = "/data/app/" + pkg + "/lib/arm64";
        setHiddenField(ai, "primaryCpuAbi", "arm64-v8a");
        ai.enabled = true;
        if (pi.activities != null) {
            for (ActivityInfo a : pi.activities) {
                a.applicationInfo = ai;
            }
        }
        return pi;
    }

    /**
     * Class name of the first activity whose intent filters have ACTION_MAIN and
     * {@code category} (getPackageArchiveInfo drops intent filters, so read the manifest).
     */
    @SuppressWarnings("deprecation")
    static String findActivity(String apkPath, String category) {
        try {
            android.content.pm.PackageParser.Package p =
                    new android.content.pm.PackageParser().parsePackage(new java.io.File(apkPath), 0);
            for (android.content.pm.PackageParser.Activity a : p.activities) {
                for (android.content.pm.PackageParser.ActivityIntentInfo ii : a.intents) {
                    if (ii.hasAction(Intent.ACTION_MAIN) && ii.hasCategory(category)) {
                        return a.className;
                    }
                }
            }
        } catch (Throwable t) {
            System.err.println("[wkhost] warn: cannot read intent filters of " + apkPath + ": " + t);
        }
        return null;
    }

    private static ActivityInfo selectActivity(PackageInfo pi, String override) {
        if (pi.activities == null || pi.activities.length == 0) {
            return null;
        }
        if (override != null) {
            for (ActivityInfo a : pi.activities) {
                if (override.equals(a.name) || a.name.endsWith("." + override)) {
                    return a;
                }
            }
        }
        for (ActivityInfo a : pi.activities) {
            if (a.name != null && a.name.endsWith(".MainActivity")) {
                return a;
            }
        }
        return pi.activities[0];
    }

    private static Method findBestAttach(Class<?> cls) throws NoSuchMethodException {
        Method best = null;
        for (Method m : cls.getDeclaredMethods()) {
            if ("attach".equals(m.getName())) {
                if (best == null || m.getParameterTypes().length > best.getParameterTypes().length) {
                    best = m;
                }
            }
        }
        if (best == null) {
            throw new NoSuchMethodException("Activity.attach");
        }
        return best;
    }

    private static Object invokeTypeDrivenAttach(
            Method m,
            Object target,
            Object ctx,
            Object at,
            Object instr,
            IBinder token,
            int ident,
            Configuration cfg,
            Application app,
            Intent intent,
            ActivityInfo actInfo,
            CharSequence label,
            Object lastNonConfig) throws Exception {
        Class<?>[] pTypes = m.getParameterTypes();
        Object[] args = new Object[pTypes.length];
        boolean usedToken = false;
        for (int i = 0; i < pTypes.length; i++) {
            Class<?> pt = pTypes[i];
            if (pt == Context.class) {
                args[i] = ctx;
            } else if ("android.app.ActivityThread".equals(pt.getName())) {
                args[i] = at;
            } else if (pt == Instrumentation.class) {
                args[i] = instr;
            } else if (pt == IBinder.class) {
                if (!usedToken) {
                    args[i] = token;
                    usedToken = true;
                } else {
                    args[i] = null;
                }
            } else if (pt == Integer.TYPE || pt == Integer.class) {
                args[i] = Integer.valueOf(ident);
            } else if (pt == Application.class) {
                args[i] = app;
            } else if (pt == Intent.class) {
                args[i] = intent;
            } else if (pt == ActivityInfo.class) {
                args[i] = actInfo;
            } else if (pt == CharSequence.class) {
                args[i] = label;
            } else if (pt == Configuration.class) {
                args[i] = cfg;
            } else if (pt == Boolean.TYPE || pt == Boolean.class) {
                args[i] = Boolean.FALSE;
            } else if ("android.app.Activity$NonConfigurationInstances".equals(pt.getName())) {
                args[i] = lastNonConfig;
            }
        }
        return m.invoke(target, args);
    }

    private static boolean invokeIfPresent(Activity target, String name, Object... values) {
        for (Method m : Activity.class.getDeclaredMethods()) {
            if (!name.equals(m.getName())) continue;
            Class<?>[] pt = m.getParameterTypes();
            if (pt.length != values.length) continue;
            try {
                m.setAccessible(true);
                m.invoke(target, values);
                return true;
            } catch (Throwable ignored) {}
        }
        return false;
    }

    /**
     * App-independent start-up: main looper, fake system services, the system
     * {@code ActivityThread} and its context. Runs once per process, either here or in
     * the zygote before the snapshot.
     */
    private static void commonInit(int width, int height, int dpi) {
        Thread.setDefaultUncaughtExceptionHandler(new Thread.UncaughtExceptionHandler() {
            @Override
            public void uncaughtException(Thread t, Throwable e) {
                System.err.println("[wkhost] uncaught on " + t.getName() + ": " + e);
                e.printStackTrace(System.err);
                System.exit(1);
            }
        });

        try {
            Looper.prepareMainLooper();
        } catch (Throwable t) {
            fail("0 (Looper.prepareMainLooper)", t);
        }

        try {
            FakeServices.install(width, height, dpi);
        } catch (Throwable t) {
            fail("1 (FakeServices.install)", t);
        }

        // What ActivityThread.main does before attach: hands the telephony and statsd mainline
        // modules their service managers (SubscriptionManager etc. NPE without it).
        try {
            Method m = Class.forName("android.app.ActivityThread").getDeclaredMethod("initializeMainlineModules");
            m.setAccessible(true);
            m.invoke(null);
        } catch (Throwable t) {
            System.err.println("[wkhost] warn: initializeMainlineModules: " + t);
        }

        try {
            Class<?> trCls = Class.forName("android.view.ThreadedRenderer");
            Method disableM = trCls.getDeclaredMethod("disable", boolean.class);
            disableM.setAccessible(true);
            disableM.invoke(null, Boolean.TRUE);
        } catch (Throwable ignored) {}

        try {
            System.err.println("[wkhost] 3a systemMain");
            Class<?> atCls = Class.forName("android.app.ActivityThread");
            Method sysMainM = atCls.getDeclaredMethod("systemMain");
            sysMainM.setAccessible(true);
            sAt = sysMainM.invoke(null);
            // ActivityThread.main() would also set this; SharedPreferences (and others) post
            // listener callbacks to it from background threads.
            try {
                Method getHandlerM = atCls.getDeclaredMethod("getHandler");
                getHandlerM.setAccessible(true);
                Field mainHandler = atCls.getDeclaredField("sMainThreadHandler");
                mainHandler.setAccessible(true);
                if (mainHandler.get(null) == null) {
                    mainHandler.set(null, getHandlerM.invoke(sAt));
                }
            } catch (Throwable t) {
                System.err.println("[wkhost] warn sMainThreadHandler: " + t);
            }

            Method getInstrM = atCls.getDeclaredMethod("getInstrumentation");
            getInstrM.setAccessible(true);
            sInstr = WkInstrumentation.install(sAt, (Instrumentation) getInstrM.invoke(sAt));

            System.err.println("[wkhost] 3b getSystemContext");
            Method getSysCtxM = atCls.getDeclaredMethod("getSystemContext");
            getSysCtxM.setAccessible(true);
            sSysCtx = (Context) getSysCtxM.invoke(sAt);
        } catch (Throwable t) {
            fail("3 (ActivityThread)", t);
        }
    }

    /**
     * {@code WkHost --system [--size WxH] [--density dpi]}: the resident system process of
     * mode 2. Hosts the fake system services and registers them with the real servicemanager;
     * app processes started with {@code --remote} reach them over binder.
     */
    private static void systemProcess(String[] args) {
        int w = 540;
        int h = 960;
        int dpi = 240;
        boolean home = false;
        String homePkg = null;
        List<String> childFlags = new ArrayList<String>();
        for (int i = 1; i < args.length; i++) {
            if ("--home".equals(args[i])) {
                home = true;
            } else if (args[i].startsWith("--home=")) {
                home = true;
                homePkg = args[i].substring("--home=".length());
            } else if ("--gpu".equals(args[i]) || "--software".equals(args[i])) {
                childFlags.add(args[i]);
            } else if ("--size".equals(args[i]) && i + 1 < args.length) {
                String[] parts = args[++i].toLowerCase().split("x");
                if (parts.length == 2) {
                    w = Integer.parseInt(parts[0]);
                    h = Integer.parseInt(parts[1]);
                }
            } else if ("--density".equals(args[i]) && i + 1 < args.length) {
                dpi = Integer.parseInt(args[++i]);
            }
        }
        if (!sPreinit) {
            commonInit(w, h, dpi);
        } else {
            FakeServices.setDisplay(w, h, dpi);
        }
        try {
            // Like system_server: AID_SYSTEM.
            android.system.Os.setgid(1000);
            android.system.Os.setuid(1000);
        } catch (android.system.ErrnoException e) {
            fail("system (setuid)", e);
        }
        long t0 = SystemClock.uptimeMillis();
        scanApps(sSysCtx);
        System.err.println("[wkhost] system: scanned " + FakeServices.packageCount() + " apps in "
                + (SystemClock.uptimeMillis() - t0) + " ms");
        FakeServices.setChildArgs(w + "x" + h, dpi, childFlags);
        FakeServices.publish();
        if (home) {
            FakeServices.startHome(homePkg);
        }
        Looper.loop();
    }

    /** System process: register system apps and every APK under /data/app. */
    private static void scanApps(Context ctx) {
        String[][] systemDirs = {
            {"/system/priv-app", "priv"}, {"/system/app", ""},
            {"/system/product/priv-app", "priv"}, {"/system/product/app", ""},
            {"/system/system_ext/priv-app", "priv"}, {"/system/system_ext/app", ""},
        };
        for (String[] d : systemDirs) {
            scanDir(ctx, d[0], true, "priv".equals(d[1]));
        }
        scanDir(ctx, "/data/app", false, false);
    }

    private static void scanDir(Context ctx, String dir, boolean system, boolean priv) {
        java.io.File[] dirs = new java.io.File(dir).listFiles();
        if (dirs == null) {
            return;
        }
        for (java.io.File d : dirs) {
            java.io.File apk = new java.io.File(d, system ? d.getName() + ".apk" : "base.apk");
            if (!apk.isFile()) {
                continue;
            }
            String path = apk.getPath();
            try {
                PackageInfo pi = parseApk(ctx, path);
                ApplicationInfo ai = pi.applicationInfo;
                if (system) {
                    ai.flags |= ApplicationInfo.FLAG_SYSTEM;
                    ai.nativeLibraryDir = d.getPath() + "/lib/arm64";
                    if (priv) {
                        setHiddenField(ai, "privateFlags",
                                getHiddenInt(ai, "privateFlags") | 0x8 /* PRIVATE_FLAG_PRIVILEGED */);
                    }
                }
                FakeServices.addPackage(pi, path,
                        findActivity(path, Intent.CATEGORY_LAUNCHER),
                        findActivity(path, Intent.CATEGORY_HOME));
            } catch (Throwable t) {
                System.err.println("[wkhost] system: skip " + path + ": " + t);
            }
        }
    }

    /**
     * Debugging: if /data/local/tmp/wkhost.stacks holds a number of seconds, print every
     * thread's stack after that long (a file, because zygote-snapshot children keep the
     * environment of the snapshot).
     */
    private static void startStackDumper() {
        final long delayMs;
        try (java.io.BufferedReader r = new java.io.BufferedReader(
                new java.io.FileReader("/data/local/tmp/wkhost.stacks"))) {
            delayMs = (long) (Double.parseDouble(r.readLine().trim()) * 1000);
        } catch (Throwable t) {
            return;
        }
        Thread th = new Thread(new Runnable() {
            @Override
            public void run() {
                try {
                    Thread.sleep(delayMs);
                } catch (InterruptedException e) {
                    return;
                }
                StringBuilder sb = new StringBuilder("[wkhost] stacks of pid " + android.os.Process.myPid() + "\n");
                for (java.util.Map.Entry<Thread, StackTraceElement[]> e : Thread.getAllStackTraces().entrySet()) {
                    sb.append("  thread \"").append(e.getKey().getName()).append("\" ").append(e.getKey().getState()).append('\n');
                    for (StackTraceElement el : e.getValue()) {
                        sb.append("    at ").append(el).append('\n');
                    }
                }
                final View root = sDecor;
                if (root != null) {
                    final StringBuilder vb = new StringBuilder("[wkhost] views of pid " + android.os.Process.myPid() + "\n");
                    final java.util.concurrent.CountDownLatch done = new java.util.concurrent.CountDownLatch(1);
                    root.post(new Runnable() {
                        @Override
                        public void run() {
                            dumpViews(root, "  ", vb);
                            done.countDown();
                        }
                    });
                    try {
                        done.await(5, java.util.concurrent.TimeUnit.SECONDS);
                    } catch (InterruptedException ignored) {}
                    sb.append(vb);
                }
                System.err.print(sb);
            }
        }, "wkhost-stacks");
        th.setDaemon(true);
        th.start();
    }

    /**
     * An implicit null check in AOT-compiled framework code: a SIGSEGV that ART's fault
     * handler turns into NullPointerException.
     */
    private static void npeTest() {
        try {
            new android.graphics.Rect().set((android.graphics.Rect) null);
            System.out.println("[npe-test] no exception?");
        } catch (NullPointerException e) {
            System.out.println("[npe-test] pid " + android.os.Process.myPid() + " caught: " + e);
        }
    }

    private static Method sDispatchOnDraw;

    /**
     * ViewRootImpl tells ViewTreeObserver.OnDrawListeners about every frame it draws;
     * WkHost draws the decor itself, so it has to as well (Launcher3, for one, holds back
     * its app list until the next draw).
     */
    private static void dispatchOnDraw(View decor) {
        try {
            if (sDispatchOnDraw == null) {
                sDispatchOnDraw = ViewTreeObserver.class.getDeclaredMethod("dispatchOnDraw");
                sDispatchOnDraw.setAccessible(true);
            }
            sDispatchOnDraw.invoke(decor.getViewTreeObserver());
        } catch (Throwable t) {
            System.err.println("[wkhost] warn dispatchOnDraw: " + t);
        }
    }

    private static void dumpViews(View v, String indent, StringBuilder out) {
        if (v.getVisibility() == View.GONE) return;
        out.append(indent).append(v.getClass().getName())
                .append(v.getVisibility() == View.VISIBLE ? "" : " INVISIBLE")
                .append(" [").append(v.getLeft()).append(',').append(v.getTop()).append(' ')
                .append(v.getWidth()).append('x').append(v.getHeight()).append(']');
        if (v.getAlpha() != 1f) out.append(" alpha=").append(v.getAlpha());
        if (v.getTranslationY() != 0f) out.append(" ty=").append(v.getTranslationY());
        if (v instanceof android.widget.TextView) {
            CharSequence t = ((android.widget.TextView) v).getText();
            if (t != null && t.length() > 0) out.append(" \"").append(t).append('"');
        }
        try {
            Object adapter = v.getClass().getMethod("getAdapter").invoke(v);
            if (adapter != null) {
                out.append(" items=").append(adapter.getClass().getMethod("getItemCount").invoke(adapter));
            }
        } catch (Throwable ignored) {}
        out.append('\n');
        if (v instanceof android.view.ViewGroup && indent.length() < 60) {
            android.view.ViewGroup g = (android.view.ViewGroup) v;
            for (int i = 0; i < g.getChildCount(); i++) {
                dumpViews(g.getChildAt(i), indent + "  ", out);
            }
        }
    }

    /**
     * Tells libwkgfx (LD_PRELOAD) which ANativeWindow is the screen; EGL window surfaces of
     * every other window (hardware bitmaps, TextureView, ...) are rendered offscreen and
     * handed to that window's consumer.
     */
    private static void markScreenSurface(Surface s) {
        try {
            Field f = Surface.class.getDeclaredField("mNativeObject");
            f.setAccessible(true);
            android.system.Os.setenv("WKGFX_PRESENT", Long.toHexString(f.getLong(s)), true);
        } catch (Throwable t) {
            System.err.println("[wkhost] warn markScreenSurface: " + t);
        }
    }

    private static int getHiddenInt(Object target, String name) {
        try {
            Field f = target.getClass().getField(name);
            return f.getInt(target);
        } catch (Throwable t) {
            return 0;
        }
    }

    /**
     * {@code WkHost --zygote [--size WxH] [--density dpi]}: do the app-independent part of
     * start-up, warm the framework the way Android's zygote does, then ask wkernel to
     * snapshot the process. The saving process ends inside that call; a process restored
     * from the snapshot returns from it and continues with the arguments it was given.
     */
    private static String[] zygote(String[] args) {
        int w = 540;
        int h = 960;
        int dpi = 240;
        for (int i = 1; i < args.length; i++) {
            if ("--size".equals(args[i]) && i + 1 < args.length) {
                String[] parts = args[++i].toLowerCase().split("x");
                if (parts.length == 2) {
                    w = Integer.parseInt(parts[0]);
                    h = Integer.parseInt(parts[1]);
                }
            } else if ("--density".equals(args[i]) && i + 1 < args.length) {
                dpi = Integer.parseInt(args[++i]);
            }
        }
        long t0 = SystemClock.uptimeMillis();
        commonInit(w, h, dpi);
        long t1 = SystemClock.uptimeMillis();
        preload();
        long t2 = SystemClock.uptimeMillis();
        System.err.println("[wkhost] zygote: init " + (t1 - t0) + " ms, preload " + (t2 - t1) + " ms");
        System.gc();
        System.runFinalization();

        int r;
        try {
            Method prctl = Class.forName("android.system.Os").getMethod(
                    "prctl", int.class, long.class, long.class, long.class, long.class);
            r = (Integer) prctl.invoke(null, PR_WK_SNAPSHOT, 0L, 0L, 0L, 0L);
        } catch (Throwable t) {
            Throwable c = t.getCause() != null ? t.getCause() : t;
            System.err.println("[wkhost] zygote: snapshot failed: " + c);
            System.exit(3);
            return null;
        }
        if (r != 1) {
            System.err.println("[wkhost] zygote: unexpected snapshot result " + r);
            System.exit(3);
        }

        // Restored: the real arguments come from /dev/wkargs, one per line.
        sPreinit = true;
        String text;
        try {
            text = new String(readAll("/dev/wkargs"), "UTF-8");
        } catch (IOException e) {
            fail("restore (/dev/wkargs)", e);
            return null;
        }
        String[] next = text.isEmpty() ? new String[0] : text.split("\n");
        int nw = w;
        int nh = h;
        int ndpi = dpi;
        for (int i = 1; i < next.length; i++) {
            if ("--size".equals(next[i]) && i + 1 < next.length) {
                String[] parts = next[i + 1].toLowerCase().split("x");
                if (parts.length == 2) {
                    nw = Integer.parseInt(parts[0]);
                    nh = Integer.parseInt(parts[1]);
                }
            } else if ("--density".equals(next[i]) && i + 1 < next.length) {
                ndpi = Integer.parseInt(next[i + 1]);
            }
        }
        if (nw != w || nh != h || ndpi != dpi) {
            System.err.println("[wkhost] warn: restored a " + w + "x" + h + "@" + dpi
                    + " zygote for " + nw + "x" + nh + "@" + ndpi);
            FakeServices.setDisplay(nw, nh, ndpi);
        }
        return next;
    }

    /** Class and resource preloading, as {@code ZygoteInit.preload} does on a device. */
    private static void preload() {
        int ok = 0;
        int bad = 0;
        try {
            String list = new String(readAll("/system/etc/preloaded-classes"), "UTF-8");
            for (String line : list.split("\n")) {
                line = line.trim();
                if (line.isEmpty() || line.startsWith("#")) {
                    continue;
                }
                try {
                    Class.forName(line, true, null);
                    ok++;
                } catch (Throwable t) {
                    bad++;
                }
            }
        } catch (Throwable t) {
            System.err.println("[wkhost] warn: preloaded-classes: " + t);
        }
        System.err.println("[wkhost] zygote: preloaded " + ok + " classes (" + bad + " failed)");
        for (String m : new String[] { "preloadResources", "preloadTextResources" }) {
            try {
                Method pm = Class.forName("com.android.internal.os.ZygoteInit").getDeclaredMethod(m);
                pm.setAccessible(true);
                pm.invoke(null);
            } catch (Throwable t) {
                Throwable c = t.getCause() != null ? t.getCause() : t;
                System.err.println("[wkhost] warn: " + m + ": " + c);
            }
        }
    }

    private static byte[] readAll(String path) throws IOException {
        java.io.ByteArrayOutputStream out = new java.io.ByteArrayOutputStream();
        byte[] buf = new byte[8192];
        try (FileInputStream in = new FileInputStream(path)) {
            int n;
            while ((n = in.read(buf)) > 0) {
                out.write(buf, 0, n);
            }
        }
        return out.toByteArray();
    }

    private static void setHiddenField(Object target, String name, Object value) {
        Class<?> c = target.getClass();
        while (c != null) {
            try {
                Field f = c.getDeclaredField(name);
                f.setAccessible(true);
                f.set(target, value);
                return;
            } catch (NoSuchFieldException ignored) {
                c = c.getSuperclass();
            } catch (Throwable ignored) {
                return;
            }
        }
    }

    private static void ensureDirs(String base) {
        new File(base).mkdirs();
        new File(base, "cache").mkdirs();
        new File(base, "files").mkdirs();
        new File(base, "shared_prefs").mkdirs();
    }

    /**
     * What ActivityThread.setupGraphicsSupport does in handleBindApplication: give HWUI a
     * disk cache under the app's code_cache dir. Skia then keeps the shader programs it
     * built (SkSL compiled to GLSL and linked) across launches, so a later start skips
     * running the SkSL compiler on the render thread, which is slow cold code here.
     */
    private static void setupShaderDiskCache(Context ctx) {
        try {
            java.io.File dir = ctx.getCodeCacheDir();
            if (dir == null) return;
            Method m = HardwareRenderer.class.getDeclaredMethod("setupDiskCache", java.io.File.class);
            m.setAccessible(true);
            m.invoke(null, dir);
        } catch (Throwable t) {
            System.err.println("[wkhost] shader disk cache: " + t);
        }
    }

    /**
     * ActivityThread.mBoundApplication, which handleBindApplication would set: the process
     * name (Application.getProcessName(), ActivityThread.currentProcessName()) and the app's
     * ApplicationInfo/LoadedApk, which some apps and hardening shells read from here.
     */
    private static void setBoundApplication(Object at, ApplicationInfo ai, Object loadedApk) {
        try {
            String procName = ai.processName != null ? ai.processName : ai.packageName;
            try {
                Method setArgV0 = android.os.Process.class.getDeclaredMethod("setArgV0", String.class);
                setArgV0.setAccessible(true);
                setArgV0.invoke(null, procName);
            } catch (Throwable ignored) {}
            Class<?> c = Class.forName("android.app.ActivityThread$AppBindData");
            java.lang.reflect.Constructor<?> k = c.getDeclaredConstructor();
            k.setAccessible(true);
            Object d = k.newInstance();
            setHiddenField(d, "processName", procName);
            setHiddenField(d, "appInfo", ai);
            setHiddenField(d, "info", loadedApk);
            setHiddenField(d, "config", FakeServices.getConfig());
            setHiddenField(at, "mBoundApplication", d);
        } catch (Throwable t) {
            System.err.println("[wkhost] warn mBoundApplication: " + t);
        }
    }

    private static void fail(String step, Throwable t) {
        System.err.println("[wkhost] step " + step + " failed: " + t);
        t.printStackTrace(System.err);
        System.exit(1);
    }

    private static void putU32(byte[] b, int off, int v) {
        b[off] = (byte) (v & 0xff);
        b[off + 1] = (byte) ((v >> 8) & 0xff);
        b[off + 2] = (byte) ((v >> 16) & 0xff);
        b[off + 3] = (byte) ((v >> 24) & 0xff);
    }

    private static long getU32(byte[] b, int off) {
        return (b[off] & 0xffL)
                | ((b[off + 1] & 0xffL) << 8)
                | ((b[off + 2] & 0xffL) << 16)
                | ((b[off + 3] & 0xffL) << 24);
    }
}
