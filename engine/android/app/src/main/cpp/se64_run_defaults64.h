/* se64_run_defaults64.h - first-start provisioning of the standard run-dir configuration
 * (R21 se64-opus-defaults1 -> v2 High 1920x1080 prefs -> v3 multi-device zero-ADB se64.env).
 * If <run>/se64.defaults.v3 is absent, every standard switch/config file that does not exist
 * yet is created (O_EXCL: never overwrites, mode 0644), then the marker is written. Once the
 * marker exists nothing is written again, so later deletions for A/B tests stay deleted. A failed
 * file leaves the marker absent (retry on the next start). A run dir already provisioned by v1 or
 * v2 (marker se64.defaults.v1 or se64.defaults.v2) only gets the v3 marker: its existing files
 * (incl. any older se64.prefs.ini or custom/absent se64.env) stay untouched. Header-only so the
 * host test compiles it. */
#ifndef SE64_RUN_DEFAULTS64_H
#define SE64_RUN_DEFAULTS64_H
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define SE64_RUN_DEFAULTS_MARKER "se64.defaults.v3"
#define SE64_RUN_DEFAULTS_MARKER_V2 "se64.defaults.v2"
#define SE64_RUN_DEFAULTS_MARKER_V1 "se64.defaults.v1"

/* se64.prefs.ini = p3-high-1080.ini (sha256 b0faf947658775a2..., 3988 bytes, CRLF): default prefs +
 * original GOG High.ini overlay + iSize 1920x1080 (= SE64_PREFS_PROFILE=default window size; O49 device run). */
static const char se64_run_defaults_prefs_ini[] =
    "[Display]\r\n"
    "fShadowDistance=8000\r\n"
    "iNumFocusShadow=4\r\n"
    "iNumSplits=2\r\n"
    "fInteriorShadowDistance=3000.0000\r\n"
    "ffocusShadowMapDoubleEveryXUnit=450.0000\r\n"
    "iShadowMapResolution=2048\r\n"
    "fDynamicDOFBlurMultiplier=0.8000\r\n"
    "fProjectedUVNormalDetailTilingScale=1.2000\r\n"
    "fProjectedUVDiffuseNormalTilingScale=0.5000\r\n"
    "bEnableProjecteUVDiffuseNormals=1\r\n"
    "bUseTAA=1\r\n"
    "bIndEnable=0\r\n"
    "bSAO_CS_Enable=0\r\n"
    "bToggleSparkles=1\r\n"
    "bSAOEnable=1\r\n"
    "bScreenSpaceReflectionEnabled=1\r\n"
    "bIBLFEnable=1\r\n"
    "uBookRatio=2\r\n"
    "bForceCreateTarget=0\r\n"
    "iReflectionResolutionDivider=2\r\n"
    "bUse64bitsHDRRenderTarget=0\r\n"
    "iSaveGameScreenShotHeighWSt=192\r\n"
    "iSaveGameScreenShotWidthWS=320\r\n"
    "iSaveGameScreenShotHeight=192\r\n"
    "iSaveGameScreenShotWidth=256\r\n"
    "iShadowMaskQuarter=4\r\n"
    "bVolumetricLightingEnable=1\r\n"
    "iVolumetricLightingQuality=1\r\n"
    "bEnableImprovedSnow=1\r\n"
    "fLightLODStartFade=3500.0000\r\n"
    "bFXAAEnabled=0\r\n"
    "fLeafAnimDampenDistEnd=4600.0000\r\n"
    "fLeafAnimDampenDistStart=3600.0000\r\n"
    "fTreesMidLODSwitchDist=9999999.0000\r\n"
    "fMeshLODFadePercentDefault=1.2000\r\n"
    "fMeshLODFadeBoundDefault=256.0000\r\n"
    "fMeshLODLevel2FadeTreeDistance=2048.0000\r\n"
    "fMeshLODLevel1FadeTreeDistance=2844.0000\r\n"
    "fMeshLODLevel2FadeDist=999999\r\n"
    "fMeshLODLevel1FadeDist=999999\r\n"
    "iVSyncPresentInterval=1\r\n"
    "fGamma=1.0000\r\n"
    "bBorderless=0\r\n"
    "bFull Screen=0\r\n"
    "iSize H=1080\r\n"
    "iSize W=1920\r\n"
    "iScreenShotIndex=0\r\n"
    "bTreesReceiveShadows=1\r\n"
    "bUsePrecipitationOcclusion=1\r\n"
    "bDrawLandShadows=0\r\n"
    "iMaxSkinDecalsPerFrame=25\r\n"
    "iMaxDecalsPerFrame=100\r\n"
    "\r\n"
    "[Imagespace]\r\n"
    "bDoDepthOfField=1\r\n"
    "bLensFlare=1\r\n"
    "\r\n"
    "[General]\r\n"
    "fLightingOutputColourClampPostSpec=1.0000\r\n"
    "fLightingOutputColourClampPostEnv=1.0000\r\n"
    "fLightingOutputColourClampPostLit=1.0000\r\n"
    "bFreebiesSeen=0\r\n"
    "bUpsellOwned=0\r\n"
    "uiMarketplaceUpdatedHash=4294967295\r\n"
    "iStoryManagerLoggingEvent=-1\r\n"
    "bEnableStoryManagerLogging=0\r\n"
    "uLargeRefLODGridSize=9\r\n"
    "\r\n"
    "[MAIN]\r\n"
    "fSkyCellRefFadeDistance=150000.0000\r\n"
    "bGamepadEnable=1\r\n"
    "bCrosshairEnabled=1\r\n"
    "fHUDOpacity=1.0000\r\n"
    "bSaveOnPause=0\r\n"
    "bSaveOnTravel=1\r\n"
    "bSaveOnWait=1\r\n"
    "bSaveOnRest=1\r\n"
    "\r\n"
    "[Bethesda.net]\r\n"
    "uPersistentUuidData3=3316409958\r\n"
    "uPersistentUuidData2=2519623470\r\n"
    "uPersistentUuidData1=2311275080\r\n"
    "uPersistentUuidData0=3318995734\r\n"
    "uCreationsResolvedEnvironment=0\r\n"
    "\r\n"
    "[Interface]\r\n"
    "fMouseCursorSpeed=1.0000\r\n"
    "bDialogueSubtitles=0\r\n"
    "bGeneralSubtitles=0\r\n"
    "bShowCompass=1\r\n"
    "\r\n"
    "[GamePlay]\r\n"
    "bShowFloatingQuestMarkers=1\r\n"
    "bShowQuestMarkers=1\r\n"
    "iDifficulty=2\r\n"
    "bCheckForMissingContentOnStartup=1\r\n"
    "\r\n"
    "[Controls]\r\n"
    "fMouseHeadingSensitivity=0.0125\r\n"
    "fGamepadHeadingSensitivity=0.6667\r\n"
    "bAlwaysRunByDefault=1\r\n"
    "bInvertYValues=0\r\n"
    "bGamePadRumble=1\r\n"
    "bUseKinect=0\r\n"
    "\r\n"
    "[Particles]\r\n"
    "iMaxDesired=750\r\n"
    "\r\n"
    "[SaveGame]\r\n"
    "fAutosaveEveryXMins=15.0000\r\n"
    "\r\n"
    "[AudioMenu]\r\n"
    "fAudioMasterVolume=1.0000\r\n"
    "fVal7=1.0000\r\n"
    "uID7=0\r\n"
    "fVal6=1.0000\r\n"
    "uID6=0\r\n"
    "fVal5=1.0000\r\n"
    "uID5=0\r\n"
    "fVal4=1.0000\r\n"
    "uID4=0\r\n"
    "fVal3=0.5000\r\n"
    "uID3=466532\r\n"
    "fVal2=0.8000\r\n"
    "uID2=554685\r\n"
    "fVal1=0.8000\r\n"
    "uID1=1007612\r\n"
    "fVal0=1.0000\r\n"
    "uID0=94881\r\n"
    "\r\n"
    "[CreationsMenu]\r\n"
    "bMusicOn=1\r\n"
    "\r\n"
    "[Clouds]\r\n"
    "fCloudLevel2Distance=262144.0000\r\n"
    "fCloudLevel1Distance=32768.0000\r\n"
    "fCloudLevel0Distance=16384.0000\r\n"
    "fCloudNearFadeDistance=9000.0000\r\n"
    "\r\n"
    "[Water]\r\n"
    "bUseWaterDisplacements=1\r\n"
    "bUseWaterRefractions=1\r\n"
    "bUseWaterReflections=1\r\n"
    "bUseWaterDepth=1\r\n"
    "\r\n"
    "[TerrainManager]\r\n"
    "fTreeLoadDistance=75000\r\n"
    "fBlockMaximumDistance=250000\r\n"
    "fBlockLevel1Distance=70000\r\n"
    "fBlockLevel0Distance=35000\r\n"
    "fSplitDistanceMult=1.5\r\n"
    "bShowLODInEditor=1\r\n"
    "\r\n"
    "[ NavMesh]\r\n"
    "fObstacleAlpha=0.5000\r\n"
    "fCoverSideHighAlpha=0.8000\r\n"
    "fCoverSideLowAlpha=0.6500\r\n"
    "fEdgeFullAlpha=1.0000\r\n"
    "fEdgeHighAlpha=0.7500\r\n"
    "fEdgeLowAlpha=0.5000\r\n"
    "fTriangleFullAlpha=0.7000\r\n"
    "fTriangleHighAlpha=0.3500\r\n"
    "fTriangleLowAlpha=0.2000\r\n"
    "fLedgeBoxHalfHeight=25.0000\r\n"
    "fEdgeDistFromVert=10.0000\r\n"
    "fEdgeThickness=10.0000\r\n"
    "fPointSize=2.5000\r\n"
    "\r\n"
    "[Trees]\r\n"
    "bRenderSkinnedTrees=1\r\n"
    "uiMaxSkinnedTreesToRender=40\r\n"
    "\r\n"
    "[Grass]\r\n"
    "fGrassStartFadeDistance=7000\r\n"
    "fGrassMaxStartFadeDistance=7000.0000\r\n"
    "fGrassMinStartFadeDistance=0.0000\r\n"
    "\r\n"
    "[Decals]\r\n"
    "bSkinnedDecals=1\r\n"
    "bDecals=1\r\n"
    "uMaxSkinDecals=100\r\n"
    "uMaxDecals=1000\r\n"
    "iMaxDecalsPerFrame=100\r\n"
    "iMaxSkinDecalsPerFrame=25\r\n"
    "\r\n"
    "[LOD]\r\n"
    "fLODFadeOutMultSkyCell=1.0000\r\n"
    "fLODFadeOutMultObjects=9\r\n"
    "fLODFadeOutMultItems=6\r\n"
    "fLODFadeOutMultActors=9\r\n"
    "\r\n";

/* Multi-device zero-ADB fresh-install se64.env (v3): only 100%-proven, SoC-agnostic
 * settings (no hardcoded CPU core masks; se64.mainaff=prime dynamically detects prime
 * cores on SD 8 Elite / SD865 / SD 8 Gen 1; PREROT=1 auto-detects 90/270/0 from BLAST
 * hint or Display.getRotation(); AAudio bursts=max adapts to hardware capacity). */
static const char se64_run_defaults_env[] =
    "# SE64 multi-device fresh-install defaults (se64.defaults.v3)\n"
    "SE64_BODY_DIAGNOSTIC=0\n"
    "SE64_DISPATCH_TRACE=0\n"
    "SE64_SYNC_TRACE=0\n"
    "SE64_CONTENTION=0\n"
    "SE64_AUDIO_PACING_DIAG=0\n"
    "SE64_CARTPOSE_DIAG=0\n"
    "SE64_BLOCK_OBSERVER_GUARD=0\n"
    "SE64_STOP_ARGS=0\n"
    "SE64_STOPDUMP=0\n"
    "SE64_QUIET_LOG=1\n"
    "SE64_QUIET_XAUDIO=1\n"
    "SE64_LIVECTL=1\n"
    "SE64_MANAGED_IDENTITY=1\n"
    "SE64_PREFS_PROFILE=default\n"
    "SE64_ANDROID_AUDIO=aaudio\n"
    "SE64_AUDIO_CALLBACK_MODE=thread\n"
    "SE64_TURN_POLICY=fifo\n"
    "SE64_TURN_PRIORITY=0\n"
    "SE64_TURN_QUANTUM=262144\n"
    "SE64_D3D11_MMAP_UPLOADS=1\n"
    "SE64_FAST_FILE_READS=1\n"
    "SE64_PAPYRUS_BUDGET_MS=50\n"
    "SE64_PAPYRUS_POSTLOAD_MS=2000\n"
    "SE64_SLEEP0_BACKOFF=1\n"
    "SE64_STT_BACKOFF=1\n"
    "SE64_SYNC_WAKE_ONE=1\n"
    "SE64_TURN_PREEMPT_FIRST=1\n"
    "SE64_DISPATCH_FAST=1\n"
    "SE64_FAST_THUNKS=1\n"
    "SE64_PRESENT_AHB=1\n"
    "SE64_PRESENT_AHB_PREROT=1\n"
    "SE64_AUDIO_TARGET_QUANTA=6\n"
    "SE64_AUDIO_REFILL=1\n"
    "SE64_AAUDIO_BUFFER_BURSTS=max\n"
    "SE64_DISPLAY_HZ=120\n"
    "SE64_DXVK_MAX_FRAME_LATENCY=1\n"
    "SE64_DXVK_FLUSH_US=8000\n"
    "SE64_DXVK_COMPILER_THREADS=2\n"
    "SE64_ENGFIXES=1\n"
    "SE64_MNFIX=2\n"
    "SE64_CTDFIXES=1\n";

typedef struct { const char *name; const char *data; size_t size; } Se64RunDefaultFile;

static const Se64RunDefaultFile se64_run_default_files[] = {
    { "se64.nt", "2abwq12l\n", 9 },
    { "se64.mapchunks", "1\n", 2 },
    { "se64.fastobj", "1\n", 2 },
    { "se64.gatescope", "1\n", 2 },
    { "se64.bridgelean", "1\n", 2 },
    { "se64.bridgefast2", "1\n", 2 },
    { "se64.gatebr", "1\n", 2 },
    { "se64.mapfuse", "1\n", 2 },
    { "se64.mainaff", "prime\n", 6 },
    { "se64.jobwake", "diag\n", 5 },
    { "se64.prefs.ini", se64_run_defaults_prefs_ini, sizeof se64_run_defaults_prefs_ini - 1 },
    { "se64.env", se64_run_defaults_env, sizeof se64_run_defaults_env - 1 },
};

typedef void (*Se64RunDefaultsLog)(const char *line);

/* 0 = created, 1 = already existed, -1 = error (errno set, partial file removed). */
static int se64_run_defaults_write_new(const char *path, const char *data, size_t size)
{
    size_t done = 0;
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (fd < 0) return errno == EEXIST ? 1 : -1;
    (void)fchmod(fd, 0644);
    while (done < size) {
        ssize_t n = write(fd, data + done, size - done);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { int e = n < 0 ? errno : EIO; close(fd); unlink(path); errno = e; return -1; }
        done += (size_t)n;
    }
    if (close(fd) != 0) { int e = errno; unlink(path); errno = e; return -1; }
    return 0;
}

/* Returns the number of files created, 0 when the marker already exists, -1 on any error. */
static int se64_run_defaults_provision(const char *run_dir, Se64RunDefaultsLog log)
{
    char path[768], line[900];
    struct stat st;
    unsigned i; int created = 0, failed = 0;
    if (!run_dir || !run_dir[0]) return -1;
    snprintf(path, sizeof path, "%s/%s", run_dir, SE64_RUN_DEFAULTS_MARKER);
    if (lstat(path, &st) == 0) return 0;
    {
        static const char *const prior_markers[] = {
            SE64_RUN_DEFAULTS_MARKER_V2,
            SE64_RUN_DEFAULTS_MARKER_V1,
        };
        for (i = 0; i < sizeof prior_markers / sizeof prior_markers[0]; ++i) {
            snprintf(path, sizeof path, "%s/%s", run_dir, prior_markers[i]);
            if (lstat(path, &st) == 0) {
                snprintf(path, sizeof path, "%s/%s", run_dir, SE64_RUN_DEFAULTS_MARKER);
                if (se64_run_defaults_write_new(path, "3\n", 2) < 0) return -1;
                snprintf(line, sizeof line, "run defaults: prior %s run dir kept unchanged (existing files not replaced), marker %s written", prior_markers[i], path);
                if (log) log(line);
                return 0;
            }
        }
    }
    for (i = 0; i < sizeof se64_run_default_files / sizeof se64_run_default_files[0]; ++i) {
        const Se64RunDefaultFile *f = &se64_run_default_files[i];
        int rc;
        if (snprintf(path, sizeof path, "%s/%s", run_dir, f->name) >= (int)sizeof path) { failed = 1; continue; }
        rc = se64_run_defaults_write_new(path, f->data, f->size);
        if (rc == 0) {
            ++created;
            snprintf(line, sizeof line, "run defaults: created %s (%zu bytes)", path, f->size);
            if (log) log(line);
        } else if (rc < 0) {
            failed = 1;
            snprintf(line, sizeof line, "run defaults: cannot create %s: %s", path, strerror(errno));
            if (log) log(line);
        }
    }
    if (failed) return -1;
    snprintf(path, sizeof path, "%s/%s", run_dir, SE64_RUN_DEFAULTS_MARKER);
    if (se64_run_defaults_write_new(path, "3\n", 2) < 0) {
        snprintf(line, sizeof line, "run defaults: cannot create marker %s: %s", path, strerror(errno));
        if (log) log(line);
        return -1;
    }
    snprintf(line, sizeof line, "run defaults: marker %s written (%d files created)", path, created);
    if (log) log(line);
    return created;
}
#endif
