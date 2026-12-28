namespace PGMutagen;

// Base Imports
using System;
using System.Runtime.InteropServices;
using System.Runtime.CompilerServices;

// Mutagen
using Mutagen.Bethesda;
using Mutagen.Bethesda.Skyrim;
using Mutagen.Bethesda.Environments;
using Mutagen.Bethesda.Plugins;
using Mutagen.Bethesda.Plugins.Records;
using Noggog;

using Mutagen.Bethesda.Plugins.Exceptions;
using Mutagen.Bethesda.Strings;
using Mutagen.Bethesda.Plugins.Binary.Streams;
using Mutagen.Bethesda.Strings.DI;
using Mutagen.Bethesda.Plugins.Aspects;
using Mutagen.Bethesda.Plugins.Assets;

using Google.FlatBuffers;
using System.Text.Json;
using System.Collections;

public static class BridgeMemory
{
    /// <summary>Frees memory handed to the native side by Marshal.AllocHGlobal or Marshal.StringToHGlobalUni.</summary>
    [UnmanagedCallersOnly(EntryPoint = "FreeBuffer", CallConvs = [typeof(CallConvCdecl)])]
    [DNNE.C99DeclCode("#include <uchar.h>")]
    public static void FreeBuffer([DNNE.C99Type("void*")] IntPtr buffer)
    {
        Marshal.FreeHGlobal(buffer);
    }
}

public static class GamePaths
{
    /// <summary>An asset's data relative path in the game's form, separated by backslashes on every platform.</summary>
    public static string Of(IAssetLinkGetter? link) => link?.DataRelativePath.Path.Replace('/', '\\') ?? string.Empty;

    /// <summary>The file name of a game path, without its extension.</summary>
    public static string FileNameWithoutExtension(string gamePath) => Path.GetFileNameWithoutExtension(gamePath.Replace('\\', '/'));
}

public static class ExceptionHandler
{
    private static string? LastExceptionMessage;

    public static void SetLastException(Exception? ex)
    {
        // Find the deepest inner exception
        while (ex is not null)
        {
            LastExceptionMessage += "\n" + ex.Message + "\n" + ex.StackTrace;
            ex = ex.InnerException;
        }
    }

    [UnmanagedCallersOnly(EntryPoint = "GetLastException", CallConvs = [typeof(CallConvCdecl)])]
    public static unsafe void GetLastException([DNNE.C99Type("char16_t**")] IntPtr* errorMessagePtr)
    {
        if (LastExceptionMessage.IsNullOrEmpty())
        {
            return;
        }

        // The message is handed over once: a call that succeeds afterwards must not report the old failure again.
        *errorMessagePtr = Marshal.StringToHGlobalUni(LastExceptionMessage);
        LastExceptionMessage = null;
    }
}

public static class MessageHandler
{
    private static Queue<Tuple<string, int>> LogQueue = [];

    // structures to keep track of warning and error messages to avoid duplicates
    private static readonly HashSet<string> WarningMessages = [];
    private static readonly HashSet<string> ErrorMessages = [];

    public static void Log(string message, int level = 0)
    {
        // Level values
        // 0: Trace
        // 1: Debug
        // 2: Info
        // 3: Warning
        // 4: Error
        // 5: Critical

        if (level == 3)
        {
            // Warning level, check for duplicates
            if (WarningMessages.Contains(message))
            {
                return;
            }
            WarningMessages.Add(message);
        }
        else if (level == 4)
        {
            // Error level, check for duplicates
            if (ErrorMessages.Contains(message))
            {
                return;
            }
            ErrorMessages.Add(message);
        }

        LogQueue.Enqueue(new Tuple<string, int>(message, level));
    }

    // Forgets the warnings and errors logged so far, so that they are logged again when they happen again.
    public static void ForgetLoggedMessages()
    {
        WarningMessages.Clear();
        ErrorMessages.Clear();
    }

    [UnmanagedCallersOnly(EntryPoint = "GetLogMessage", CallConvs = [typeof(CallConvCdecl)])]
    public static unsafe void GetLogMessage([DNNE.C99Type("char16_t**")] IntPtr* messagePtr, [DNNE.C99Type("int*")] int* level)
    {
        if (LogQueue.Count == 0)
        {
            return;
        }

        var logMessage = LogQueue.Dequeue();
        string message = logMessage.Item1;
        *messagePtr = Marshal.StringToHGlobalUni(logMessage.Item1);
        *level = logMessage.Item2;
    }
}

class StructuralArrayComparer : IEqualityComparer<string[]>
{
    public bool Equals(string[]? x, string[]? y)
    {
        return StructuralComparisons.StructuralEqualityComparer.Equals(x, y);
    }

    public int GetHashCode(string[] obj)
    {
        return StructuralComparisons.StructuralEqualityComparer.GetHashCode(obj);
    }
}

public class PGMutagen
{
    //
    // Class Members
    //

    private static SkyrimMod? OutMod;
    private static IGameEnvironment<ISkyrimMod, ISkyrimModGetter>? Env;
    private static Dictionary<string, List<Tuple<FormKey, string>>> ModelUses = [];
    // Winning model records by form key, filled together with ModelUses. Resolving an untyped major record through the
    // link cache is very slow, and every model use needs its record.
    private static Dictionary<FormKey, IMajorRecordGetter> ModelRecords = [];
    private static Dictionary<FormKey, IMajorRecord?> ModifiedRecords = [];
    private static Dictionary<string[], Tuple<ITextureSet, bool>> NewTextureSets = new(new StructuralArrayComparer());
    private static SortedSet<uint> allocatedFormIDs = [];
    private static uint lastUsedFormID = 1;

    // Baseline captured immediately after PopulateObjs() to support rerun resets.
    private static List<ITextureSet> InitialOutModTextureSets = [];
    private static SortedSet<uint> InitialAllocatedFormIDs = [];
    private static uint InitialLastUsedFormID = 1;


    private static SkyrimRelease GameType;
    private static Language PluginLanguage = Language.English;

    // tracks masters in each split plugin
    private static List<HashSet<ModKey>> OutputMasterTracker = [];
    private static List<SkyrimMod> OutputSplitMods = [];

    // The stock model path and alternate textures of every record model SetModelUses changed, by form key and sub
    // model, and the stock texture set every created texture set replaced: what SaveStockRecords writes for PGLite.
    private sealed record StockAlternateTexture(string Name, int Index, FormKey TextureSet);
    private sealed record StockModel(string File, List<StockAlternateTexture> AlternateTextures);
    private static Dictionary<FormKey, Dictionary<string, StockModel>> StockModels = [];
    private static Dictionary<uint, FormKey> TextureSetOrigins = [];
    private const int StockRecordsVersion = 1;

    private class Utf8EncodingWrapper : IMutagenEncodingProvider
    {
        public IMutagenEncoding GetEncoding(GameRelease release, Language language)
        {
            return MutagenEncoding._utf8;
        }
    }

    //
    // Public API
    //

    [UnmanagedCallersOnly(EntryPoint = "Initialize", CallConvs = [typeof(CallConvCdecl)])]
    public static unsafe void Initialize(
      [DNNE.C99Type("const int")] int gameType,
      [DNNE.C99Type("const char16_t*")] IntPtr exePath,
      [DNNE.C99Type("const char16_t*")] IntPtr dataPathPtr,
      [DNNE.C99Type("const char16_t**")] IntPtr* loadOrder,
      [DNNE.C99Type("const unsigned int")] uint pluginLang)
    {
        try
        {
            // Set base directory so Mutagen can resolve assemblies relative to our DLL location
            string ExePath = Marshal.PtrToStringUni(exePath) ?? string.Empty;
            AppContext.SetData("APP_CONTEXT_BASE_DIRECTORY", ExePath);

            // A new environment reports its problems again, even those that a previous one reported.
            MessageHandler.ForgetLoggedMessages();

            // Main method
            string dataPath = Marshal.PtrToStringUni(dataPathPtr) ?? string.Empty;
            MessageHandler.Log("[Initialize] Data Path: " + dataPath, 0);

            PluginLanguage = (Language)pluginLang;
            GameType = (SkyrimRelease)gameType;
            OutMod = new SkyrimMod(ModKey.FromFileName("PGPatcher.esp"), GameType);

            // A new environment starts without the patching state of a previous one
            ModifiedRecords.Clear();
            NewTextureSets = new Dictionary<string[], Tuple<ITextureSet, bool>>(new StructuralArrayComparer());
            OutputMasterTracker.Clear();
            OutputSplitMods.Clear();
            StockModels.Clear();
            TextureSetOrigins.Clear();
            allocatedFormIDs.Clear();
            lastUsedFormID = 1;
            InitialOutModTextureSets = [];
            InitialAllocatedFormIDs = [];
            InitialLastUsedFormID = 1;

            // First, convert the pointers to proper strings
            List<ModKey> loadOrderList = [];
            for (int i = 0; loadOrder[i] != IntPtr.Zero; i++)
            {
                var curModName = Marshal.PtrToStringUni(loadOrder[i]) ?? string.Empty;
                if (curModName.IsNullOrEmpty())
                {
                    continue;
                }

                loadOrderList.Add(ModKey.FromFileName(curModName));
            }

            // Stores mods that have missing masters
            HashSet<ModKey> modsWithMissingMasters = [];

            // Create validMods to indicate all mods which actually exist and are loadable
            HashSet<ModKey> validMods = [];
            foreach (var modKey in loadOrderList)
            {
                string modPath = Path.Combine(dataPath, modKey.FileName);
                if (File.Exists(modPath))
                {
                    validMods.Add(modKey);
                }
            }

            // Loop through loadOrderList and determine if any mods have missing masters
            List<ModKey> finalLoadOrderList = [];
            foreach (var modKey in loadOrderList)
            {
                if (!validMods.Contains(modKey))
                {
                    // skip mods that don't exist
                    continue;
                }

                string modPath = Path.Combine(dataPath, modKey.FileName);
                ISkyrimModDisposableGetter? curMod = null;
                try
                {
                    curMod = SkyrimMod.Create(GameType).FromPath(modPath).Construct();
                }
                catch (Exception)
                {
                    // failed to load mod, skip
                    MessageHandler.Log("Failed to read plugin: " + modKey.FileName, 4);

                    // add to missing masters
                    modsWithMissingMasters.Add(modKey);

                    continue;
                }
                // loop through masters
                bool currentModHasMissingMasters = false;
                for (int j = 0; j < curMod.MasterReferences.Count; j++)
                {
                    var masterModKey = curMod.MasterReferences[j].Master;
                    if (!validMods.Contains(masterModKey) || modsWithMissingMasters.Contains(masterModKey))
                    {
                        modsWithMissingMasters.Add(masterModKey);
                        currentModHasMissingMasters = true;
                    }
                }

                if (!currentModHasMissingMasters)
                {
                    finalLoadOrderList.Add(modKey);
                }
                else
                {
                    modsWithMissingMasters.Add(modKey);
                    MessageHandler.Log("Plugin has missing masters: " + modKey.FileName, 4);
                }
            }

            var stringReadParams = new StringsReadParameters()
            {
                TargetLanguage = PluginLanguage,
                EncodingProvider = new Utf8EncodingWrapper()
            };

            MessageHandler.Log("[Initialize] Load order: " + string.Join(", ", finalLoadOrderList.Select(x => x.FileName.String)), 1);

            try
            {
                Env = GameEnvironment.Typical.Builder<ISkyrimMod, ISkyrimModGetter>((GameRelease)GameType)
                    .WithTargetDataFolder(dataPath)
                    .WithLoadOrder(finalLoadOrderList.ToArray())
                    .WithOutputMod(OutMod)
                    .WithStringParameters(stringReadParams)
                    .Build();

                MessageHandler.Log("[Initialize] Environment load order: " + string.Join(", ", Env.LoadOrder.ListedOrder.Select(x => x.ModKey.FileName.String + (x.Mod is null ? " (not loaded)" : string.Empty))), 1);
            }
            catch (Exception ex)
            {
                MessageHandler.Log("Failed to build plugin environment. This is usually due to a bad plugin in your load order. Message: " + ex.Message, 5);
            }
        }
        catch (Exception ex)
        {
            ExceptionHandler.SetLastException(ex);
        }
    }

    [UnmanagedCallersOnly(EntryPoint = "PopulateObjs", CallConvs = [typeof(CallConvCdecl)])]
    public static void PopulateObjs([DNNE.C99Type("const char16_t*")] IntPtr oldPGPluginPath)
    {
        try
        {
            if (Env is null)
            {
                throw new Exception("Initialize must be called before PopulateObjs");
            }

            if (OutMod is null)
            {
                throw new Exception("OutMod is null in PopulateObjs");
            }

            // Get path to old PG plugin
            string oldModPath = Marshal.PtrToStringUni(oldPGPluginPath) ?? string.Empty;
            if (!oldModPath.IsNullOrEmpty() && File.Exists(oldModPath))
            {
                MessageHandler.Log("Loading old output plugin for cache " + oldModPath, 2);
                // Add all old PG records to output mod
                using var oldMod = SkyrimMod.Create(GameType).FromPath(oldModPath).Construct();
                // loop through all texture sets in old mod
                foreach (var txst in oldMod.TextureSets)
                {
                    var newFormKey = new FormKey(OutMod.ModKey, txst.FormKey.ID);
                    var newTXSTObj = txst.Duplicate(newFormKey);

                    // Add to output mod
                    OutMod.TextureSets.Add(newTXSTObj);
                    allocatedFormIDs.Add(newTXSTObj.FormKey.ID);
                    lastUsedFormID = newTXSTObj.FormKey.ID;

                    // Add to dictionary (mark as unused)
                    var textures = GetTextureSet(newTXSTObj);
                    NewTextureSets[textures] = new Tuple<ITextureSet, bool>(newTXSTObj, false);
                }
            }

            PopulateModelUses();

            // Capture baseline immediately after PopulateObjs so reruns can reset to this state.
            SavePatchingBaselineFromCurrentOutMod();
        }
        catch (Exception ex)
        {
            ExceptionHandler.SetLastException(ex);
        }
    }

    private static void PopulateModelUses()
    {
        MessageHandler.Log("Reading model records from plugins", 1);

        ModelUses = [];
        ModelRecords = [];

        foreach (var modelMajorRec in EnumerateModelRecordsSafe())
        {
            if (modelMajorRec.FormKey.ModKey == ModKey.Null)
            {
                // null modkey, this is invalid and we should skip
                continue;
            }

            // Will store models to check later
            var ModelRecs = GetModelElems(modelMajorRec);

            if (ModelRecs.Count == 0)
            {
                // Skip if there are no MODL records in this record
                continue;
            }

            ModelRecords[modelMajorRec.FormKey] = modelMajorRec;

            foreach (var modelRec in ModelRecs)
            {
                // add to model uses
                string meshName;
                try
                {
                    if (modelRec.Item1.File.IsNullOrEmpty())
                    {
                        continue;
                    }
                    meshName = GamePaths.Of(modelRec.Item1.File).ToLowerInvariant();
                }
                catch (Exception)
                {
                    MessageHandler.Log("Unable to read model path: " + GetRecordDesc(modelMajorRec), 3);
                    continue;
                }

                var curTuple = new Tuple<FormKey, string>(modelMajorRec.FormKey, modelRec.Item2);

                // Check if we need to also add the weight counterpart
                bool isWeighted = false;
                if (modelMajorRec is IArmorAddonGetter armorAddonGetter)
                {
                    if (((modelRec.Item2 == "MALE" || modelRec.Item2 == "1STMALE") && armorAddonGetter.WeightSliderEnabled.Male) || ((modelRec.Item2 == "FEMALE" || modelRec.Item2 == "1STFEMALE") && armorAddonGetter.WeightSliderEnabled.Female))
                    {
                        isWeighted = true;
                    }
                }
                if (isWeighted)
                {
                    // weight slider is enabled
                    string weightMeshName = string.Empty;
                    if (meshName.EndsWith("_0.nif"))
                    {
                        // replace _0.nif with _1.nif
                        weightMeshName = string.Concat(meshName.AsSpan(0, meshName.Length - 6), "_1.nif");
                    }
                    else if (meshName.EndsWith("_1.nif"))
                    {
                        // replace _1.nif with _0.nif
                        weightMeshName = string.Concat(meshName.AsSpan(0, meshName.Length - 6), "_0.nif");
                    }
                    else
                    {
                        MessageHandler.Log("Weight slider enabled but mesh name doesn't end with _0.nif or _1.nif: " + GetRecordDesc(modelMajorRec), 3);
                        continue;
                    }

                    if (!weightMeshName.IsNullOrEmpty())
                    {
                        // Add weighted model use
                        if (!ModelUses.ContainsKey(weightMeshName))
                        {
                            ModelUses[weightMeshName] = [];
                        }

                        ModelUses[weightMeshName].Add(curTuple);
                    }
                }

                // Add regular model use
                if (!ModelUses.ContainsKey(meshName))
                {
                    ModelUses[meshName] = [];
                }

                ModelUses[meshName].Add(curTuple);
            }
        }
    }

    private static bool ResolveModelRecord(FormKey formKey, out IMajorRecordGetter modelRec)
    {
        if (ModelRecords.TryGetValue(formKey, out var knownRec))
        {
            modelRec = knownRec;
            return true;
        }

        if (Env is not null && Env.LinkCache.TryResolve<IMajorRecordGetter>(formKey, out var resolvedRec))
        {
            modelRec = resolvedRec;
            return true;
        }

        modelRec = null!;
        return false;
    }

    // The mutable copy of a record the output overrides: the one an earlier update made, or a new copy of the winning
    // record. Null when the record cannot be copied, which is remembered so it is skipped from then on.
    private static IMajorRecord? GetMutableRecord(FormKey formKey, IMajorRecordGetter existingRecord)
    {
        if (ModifiedRecords.TryGetValue(formKey, out IMajorRecord? modifiedRecord))
        {
            return modifiedRecord;
        }

        try
        {
            return existingRecord.DeepCopy();
        }
        catch (Exception)
        {
            MessageHandler.Log("Failed to copy model record: " + GetRecordDesc(existingRecord), 4);
            ModifiedRecords[formKey] = null;
            return null;
        }
    }

    // Whether the output overrides any record so far, which is when a plugin gets written.
    [UnmanagedCallersOnly(EntryPoint = "HasModifiedRecords", CallConvs = [typeof(CallConvCdecl)])]
    public static unsafe void HasModifiedRecords([DNNE.C99Type("int*")] int* hasModifiedRecords)
    {
        *hasModifiedRecords = ModifiedRecords.Values.Any(record => record is not null) ? 1 : 0;
    }

    [UnmanagedCallersOnly(EntryPoint = "ResetPatchingState", CallConvs = [typeof(CallConvCdecl)])]
    public static void ResetPatchingState([DNNE.C99Type("const int")] int _reserved)
    {
        try
        {
            if (Env is null || OutMod is null)
            {
                throw new Exception("Initialize must be called before ResetPatchingState");
            }

            // Reset all per-patch mutable state.
            ModifiedRecords.Clear();
            OutputMasterTracker.Clear();
            OutputSplitMods.Clear();
            StockModels.Clear();
            TextureSetOrigins.Clear();

            // Restore allocation state from the post-PopulateObjs baseline.
            allocatedFormIDs = [.. InitialAllocatedFormIDs];
            lastUsedFormID = InitialLastUsedFormID;

            // Recreate output plugin and re-add baseline texture sets from the old plugin snapshot.
            OutMod = new SkyrimMod(ModKey.FromFileName("PGPatcher.esp"), GameType);

            NewTextureSets = new Dictionary<string[], Tuple<ITextureSet, bool>>(new StructuralArrayComparer());
            foreach (var baselineTXST in InitialOutModTextureSets)
            {
                var newFormKey = new FormKey(OutMod.ModKey, baselineTXST.FormKey.ID);
                var newTXSTObj = baselineTXST.Duplicate(newFormKey);

                OutMod.TextureSets.Add(newTXSTObj);

                var textures = GetTextureSet(newTXSTObj);
                NewTextureSets[textures] = new Tuple<ITextureSet, bool>(newTXSTObj, false);
            }
        }
        catch (Exception ex)
        {
            ExceptionHandler.SetLastException(ex);
        }
    }

    // esmMode: 0 = ESM flag only PGPatcher.esp, 1 = ESM flag all output plugins, 2 = no ESM flags
    [UnmanagedCallersOnly(EntryPoint = "Finalize", CallConvs = [typeof(CallConvCdecl)])]
    public static void Finalize([DNNE.C99Type("const char16_t*")] IntPtr outputPathPtr, [DNNE.C99Type("const int")] int esmMode)
    {
        try
        {
            if (Env is null || OutMod == null)
            {
                throw new Exception("Initialize must be called before Finalize");
            }

            // Remove unused texture sets from NewTextureSets
            foreach (var texSetEntry in NewTextureSets)
            {
                if (!texSetEntry.Value.Item2)
                {
                    // not used, remove from OutMod
                    OutMod.TextureSets.Remove(texSetEntry.Value.Item1);
                }
            }

            // calculate maximum form ID
            uint maxFormID = 0;
            foreach (var txst in OutMod.TextureSets)
            {
                maxFormID = Math.Max(maxFormID, txst.FormKey.ID);
            }

            // Get output path from C++
            string outputPath = Marshal.PtrToStringUni(outputPathPtr) ?? string.Empty;

            // Check if OutMod can be ESL flagged
            OutMod.IsSmallMaster = maxFormID <= 0xFFF;
            OutMod.IsMaster = esmMode != 2;

            // The split plugins are built from the modified records on every call, so that saving again (for example
            // with another ESM mode) does not add the same records a second time.
            OutputMasterTracker.Clear();
            OutputSplitMods.Clear();

            bool OutModNeeded = OutMod.EnumerateMajorRecords().Any();
            bool HasModifiedRecords = ModifiedRecords.Count > 0;

            if (!OutModNeeded && !HasModifiedRecords)
            {
                // No records to write, return early
                return;
            }

            if (OutModNeeded)
            {
                // Write OutMod
                // We disable formid compactness check for VR specifically as we require Skyrim VR ESL support mod so we CAN use those extra formids
                OutMod.BeginWrite
                    .ToPath(Path.Combine(outputPath, OutMod.ModKey.FileName))
                    .WithLoadOrder(Env.LoadOrder)
                    .NoFormIDCompactnessCheck()
                    .Write();
            }

            // Add all modified model records to the output mod
            foreach (var rec in ModifiedRecords)
            {
                var ModifiedRecord = rec.Value;
                if (ModifiedRecord is null)
                {
                    // invalid record, skip
                    continue;
                }

                var outputMod = GetModToAdd(ModifiedRecord);

                if (ModifiedRecord is ITranslatedNamed namedRec)
                {
                    if (namedRec.Name != null && namedRec.Name.TryLookup(PluginLanguage, out var localizedName))
                    {
                        namedRec.Name = localizedName;
                    }
                }

                if (ModifiedRecord is Mutagen.Bethesda.Skyrim.Activator activator)
                {
                    if (activator.ActivateTextOverride != null && activator.ActivateTextOverride.TryLookup(PluginLanguage, out var localizedActivateText))
                    {
                        activator.ActivateTextOverride = localizedActivateText;
                    }
                    outputMod.Activators.Add(activator);
                }
                else if (ModifiedRecord is Ammunition ammunition)
                {
                    outputMod.Ammunitions.Add(ammunition);
                }
                else if (ModifiedRecord is AnimatedObject @object)
                {
                    outputMod.AnimatedObjects.Add(@object);
                }
                else if (ModifiedRecord is Armor armor)
                {
                    outputMod.Armors.Add(armor);
                }
                else if (ModifiedRecord is ArmorAddon addon)
                {
                    outputMod.ArmorAddons.Add(addon);
                }
                else if (ModifiedRecord is ArtObject object1)
                {
                    outputMod.ArtObjects.Add(object1);
                }
                else if (ModifiedRecord is BodyPartData data)
                {
                    outputMod.BodyParts.Add(data);
                }
                else if (ModifiedRecord is Book book)
                {
                    outputMod.Books.Add(book);
                }
                else if (ModifiedRecord is CameraShot shot)
                {
                    outputMod.CameraShots.Add(shot);
                }
                else if (ModifiedRecord is Climate climate)
                {
                    outputMod.Climates.Add(climate);
                }
                else if (ModifiedRecord is Container container)
                {
                    outputMod.Containers.Add(container);
                }
                else if (ModifiedRecord is Door door)
                {
                    outputMod.Doors.Add(door);
                }
                else if (ModifiedRecord is Explosion explosion)
                {
                    outputMod.Explosions.Add(explosion);
                }
                else if (ModifiedRecord is Flora flora)
                {
                    if (flora.ActivateTextOverride != null && flora.ActivateTextOverride.TryLookup(PluginLanguage, out var localizedName))
                    {
                        flora.ActivateTextOverride = localizedName;
                    }
                    outputMod.Florae.Add(flora);
                }
                else if (ModifiedRecord is Furniture furniture)
                {
                    outputMod.Furniture.Add(furniture);
                }
                else if (ModifiedRecord is Grass grass)
                {
                    outputMod.Grasses.Add(grass);
                }
                else if (ModifiedRecord is Hazard hazard)
                {
                    outputMod.Hazards.Add(hazard);
                }
                else if (ModifiedRecord is HeadPart part)
                {
                    outputMod.HeadParts.Add(part);
                }
                else if (ModifiedRecord is IdleMarker marker)
                {
                    outputMod.IdleMarkers.Add(marker);
                }
                else if (ModifiedRecord is Impact impact)
                {
                    outputMod.Impacts.Add(impact);
                }
                else if (ModifiedRecord is Ingestible ingestible)
                {
                    outputMod.Ingestibles.Add(ingestible);
                }
                else if (ModifiedRecord is Ingredient ingredient)
                {
                    outputMod.Ingredients.Add(ingredient);
                }
                else if (ModifiedRecord is Key key)
                {
                    outputMod.Keys.Add(key);
                }
                else if (ModifiedRecord is LeveledNpc npc)
                {
                    outputMod.LeveledNpcs.Add(npc);
                }
                else if (ModifiedRecord is Light light)
                {
                    outputMod.Lights.Add(light);
                }
                else if (ModifiedRecord is MaterialObject object2)
                {
                    outputMod.MaterialObjects.Add(object2);
                }
                else if (ModifiedRecord is MiscItem item)
                {
                    outputMod.MiscItems.Add(item);
                }
                else if (ModifiedRecord is MoveableStatic rec_static)
                {
                    outputMod.MoveableStatics.Add(rec_static);
                }
                else if (ModifiedRecord is Projectile projectile)
                {
                    outputMod.Projectiles.Add(projectile);
                }
                else if (ModifiedRecord is Scroll scroll)
                {
                    outputMod.Scrolls.Add(scroll);
                }
                else if (ModifiedRecord is SoulGem gem)
                {
                    outputMod.SoulGems.Add(gem);
                }
                else if (ModifiedRecord is Static static1)
                {
                    outputMod.Statics.Add(static1);
                }
                else if (ModifiedRecord is TalkingActivator activator1)
                {
                    outputMod.TalkingActivators.Add(activator1);
                }
                else if (ModifiedRecord is Tree tree)
                {
                    outputMod.Trees.Add(tree);
                }
                else if (ModifiedRecord is Weapon weapon)
                {
                    outputMod.Weapons.Add(weapon);
                }
            }

            // New load order
            var newLo = Env.LoadOrder.ListedOrder.Select(x => x.ModKey);

            if (OutModNeeded)
            {
                newLo = newLo.And(OutMod.ModKey);
            }

            foreach (var mod in OutputSplitMods)
            {
                // Add each _X.esp plugin to the new load order
                newLo = newLo.And(mod.ModKey);
            }

            // Loop through each output split mod
            foreach (var mod in OutputSplitMods)
            {
                // Set ESL flag (these plugins can ALWAYS be ESL flagged because every record is an override)
                mod.IsSmallMaster = true;

                // Set ESM flag if user wants
                if (esmMode == 1)
                {
                    mod.IsMaster = true;
                }

                // Write the output plugin
                if (OutModNeeded)
                {
                    mod.BeginWrite
                        .ToPath(Path.Combine(outputPath, mod.ModKey.FileName))
                        .WithLoadOrder(newLo)
                        .WithDataFolder(Env.DataFolderPath)
                        .WithExtraIncludedMasters(OutMod.ModKey)
                        .WithEmbeddedEncodings(new EncodingBundle(NonTranslated: MutagenEncoding._1252, NonLocalized: MutagenEncoding._utf8))
                        .Write();
                }
                else
                {
                    mod.BeginWrite
                        .ToPath(Path.Combine(outputPath, mod.ModKey.FileName))
                        .WithLoadOrder(newLo)
                        .WithDataFolder(Env.DataFolderPath)
                        .WithEmbeddedEncodings(new EncodingBundle(NonTranslated: MutagenEncoding._1252, NonLocalized: MutagenEncoding._utf8))
                        .Write();
                }
            }
        }
        catch (Exception ex)
        {
            ExceptionHandler.SetLastException(ex);
        }
    }

    [UnmanagedCallersOnly(EntryPoint = "GetModelUses", CallConvs = [typeof(CallConvCdecl)])]
    public static unsafe void GetModelUses(
      [DNNE.C99Type("const char16_t*")] IntPtr modelPathPtr,
      [DNNE.C99Type("unsigned int*")] uint* length,
      [DNNE.C99Type("uint8_t**")] byte** bufferPtr)
    {
        try
        {
            if (Env is null)
            {
                throw new Exception("Initialize must be called before GetModelUses");
            }

            if (length is null)
            {
                throw new Exception("length pointer is null");
            }

            var builder = new FlatBufferBuilder(1024);

            // Get the lowercase nifname (with meshes\ prefix) from C++
            string nifName = Marshal.PtrToStringUni(modelPathPtr)?.ToLowerInvariant() ?? string.Empty;

            // find all uses
            if (!ModelUses.TryGetValue(nifName, out List<Tuple<FormKey, string>>? modelRecUsesList))
            {
                // No uses for this model
                *length = 0;
                return;
            }

            var modelUseOffsets = new List<Offset<PGMutagenBuffers.ModelUse>>();

            // loop through each use
            for (int i = 0; i < modelRecUsesList.Count; i++)
            {
                var formKey = modelRecUsesList[i].Item1;
                var subModel = modelRecUsesList[i].Item2;

                // Try to resolve the model record and submodel
                if (!ResolveModelRecord(formKey, out var modelRec) ||
                    GetModelElemBySubModel(modelRec, subModel) is not { } matchedModel)
                {
                    MessageHandler.Log($"Failed to resolve model record: {GetRecordDesc(formKey)}", 4);
                    continue;
                }

                var altTexVector = new VectorOffset();
                if (matchedModel.AlternateTextures is not null)
                {
                    var altTexOffsets = new List<Offset<PGMutagenBuffers.AlternateTexture>>();

                    for (int j = 0; j < matchedModel.AlternateTextures.Count; j++)
                    {
                        var altTexIdx = matchedModel.AlternateTextures[j].Index;
                        var newTXST = matchedModel.AlternateTextures[j].NewTexture;

                        var textureSetOffsets = new List<Offset<PGMutagenBuffers.TextureSet>>();

                        // find newTXST record
                        var textures = new string[8];
                        if (Env.LinkCache.TryResolve<ITextureSetGetter>(newTXST.FormKey, out var newTXSTRec))
                        {
                            // The 8 strings in textureset are:
                            // newTXSTRec.Texture1 - Texture8
                            textures = GetTextureSet(newTXSTRec);
                            for (int k = 0; k < 8; k++)
                            {
                                if (textures[k].IsNullOrEmpty())
                                {
                                    continue;
                                }

                                textures[k] = AddPrefixIfNotExists("textures\\", textures[k]);
                            }
                        }
                        else
                        {
                            // the 8 strings in the textureset should exist but all be empty
                            textures = [.. Enumerable.Repeat(string.Empty, 8)];
                        }

                        // Build the TextureSet
                        var textureSetVec = PGMutagenBuffers.TextureSet.CreateTexturesVector(
                            builder,
                            [.. textures.Select(s => builder.CreateString(s))]
                        );

                        PGMutagenBuffers.TextureSet.StartTextureSet(builder);
                        PGMutagenBuffers.TextureSet.AddTextures(builder, textureSetVec);
                        var textureSetOffset = PGMutagenBuffers.TextureSet.EndTextureSet(builder);

                        // Build the AlternateTexture (slots now holds a single TextureSet, not a vector)
                        PGMutagenBuffers.AlternateTexture.StartAlternateTexture(builder);
                        PGMutagenBuffers.AlternateTexture.AddSlotId(builder, altTexIdx);
                        // add slot_id_new if you have a value for it
                        PGMutagenBuffers.AlternateTexture.AddSlots(builder, textureSetOffset);
                        var altTexOffset = PGMutagenBuffers.AlternateTexture.EndAlternateTexture(builder);

                        altTexOffsets.Add(altTexOffset);
                    }

                    altTexVector = PGMutagenBuffers.ModelUse.CreateAlternateTexturesVector(builder, [.. altTexOffsets]);
                }
                else
                {
                    altTexVector = PGMutagenBuffers.ModelUse.CreateAlternateTexturesVector(builder, []);
                }

                // check if this is IStaticGetter for materials
                bool is_singlePass = false;
                if (modelRec is IStaticGetter staticRec && Env.LinkCache.TryResolve<IMaterialObjectGetter>(staticRec.Material.FormKey, out var materialRec))
                {
                    is_singlePass = (materialRec.Flags & MaterialObject.Flag.SinglePass) != 0;
                }

                bool is_weighted = false;
                if (modelRec is IArmorAddonGetter armorAddonRec)
                {
                    if (((subModel == "MALE" || subModel == "1STMALE") && armorAddonRec.WeightSliderEnabled.Male) || ((subModel == "FEMALE" || subModel == "1STFEMALE") && armorAddonRec.WeightSliderEnabled.Female))
                    {
                        is_weighted = true;
                    }
                }

                // Record flag 24
                bool is_ignored = (modelRec.MajorRecordFlagsRaw & 0x01000000) != 0;

                string recType = GetXEditTypeFromType(modelRec);

                var modNameOffset = builder.CreateString(formKey.ModKey.FileName);
                var subModelOffset = builder.CreateString(subModel);
                var modelNameOffset = builder.CreateString(nifName);
                var recTypeOffset = builder.CreateString(recType);

                PGMutagenBuffers.ModelUse.StartModelUse(builder);
                PGMutagenBuffers.ModelUse.AddModName(builder, modNameOffset);
                PGMutagenBuffers.ModelUse.AddFormId(builder, formKey.ID);
                PGMutagenBuffers.ModelUse.AddSubModel(builder, subModelOffset);
                PGMutagenBuffers.ModelUse.AddIsWeighted(builder, is_weighted);
                PGMutagenBuffers.ModelUse.AddMeshFile(builder, modelNameOffset);
                PGMutagenBuffers.ModelUse.AddSinglepassMato(builder, is_singlePass);
                PGMutagenBuffers.ModelUse.AddIsIgnored(builder, is_ignored);
                PGMutagenBuffers.ModelUse.AddType(builder, recTypeOffset);
                PGMutagenBuffers.ModelUse.AddAlternateTextures(builder, altTexVector);
                var modelUseOffset = PGMutagenBuffers.ModelUse.EndModelUse(builder);

                modelUseOffsets.Add(modelUseOffset);
            }

            var usesVector = PGMutagenBuffers.ModelUses.CreateUsesVector(builder, [.. modelUseOffsets]);
            PGMutagenBuffers.ModelUses.StartModelUses(builder);
            PGMutagenBuffers.ModelUses.AddUses(builder, usesVector);
            var rootOffset = PGMutagenBuffers.ModelUses.EndModelUses(builder);
            builder.Finish(rootOffset.Value);

            var byteArray = builder.SizedByteArray(); // fully serialized FlatBuffer
            *length = (uint)byteArray.Length;

            // Allocate memory for C++ side
            *bufferPtr = (byte*)Marshal.AllocHGlobal(byteArray.Length);
            Marshal.Copy(byteArray, 0, (IntPtr)(*bufferPtr), byteArray.Length);
        }
        catch (Exception ex)
        {
            ExceptionHandler.SetLastException(ex);
        }
    }

    [UnmanagedCallersOnly(EntryPoint = "SetModelUses", CallConvs = [typeof(CallConvCdecl)])]
    public static unsafe void SetModelUses(
      [DNNE.C99Type("const unsigned int")] uint length,
      [DNNE.C99Type("const uint8_t*")] byte* bufferPtr)
    {
        try
        {
            if (Env is null)
            {
                throw new Exception("Initialize must be called before SetModelUses");
            }

            if (OutMod is null)
            {
                throw new Exception("OutMod is null in SetModelUses");
            }

            if (length == 0 || bufferPtr == null)
            {
                return;
            }

            // Convert bufferPtr to span
            Span<byte> bufferSpan = new(bufferPtr, (int)length);

            // Load onto buffer
            var buffer = new ByteBuffer(bufferSpan.ToArray());
            var modelUses = PGMutagenBuffers.ModelUses.GetRootAsModelUses(buffer);

            // Loop through each model use
            for (int i = 0; i < modelUses.UsesLength; i++)
            {
                var modelUseContainer = modelUses.Uses(i);
                if (!modelUseContainer.HasValue)
                {
                    continue;
                }

                var modelUse = modelUseContainer.Value;
                var searchFormKey = new FormKey(modelUse.ModName, modelUse.FormId);

                // Find winning record for this formkey
                if (!ResolveModelRecord(searchFormKey, out var existingRecord))
                {
                    // Record doesn't exist, skip
                    throw new Exception("Failed to resolve model record for formkey: " + searchFormKey);
                }

                // Find model record this use refers to
                var matchExistingElem = GetModelElemBySubModel(existingRecord, modelUse.SubModel);
                if (matchExistingElem is null)
                {
                    throw new Exception("Failed to find submodel: " + modelUse.SubModel + " in record: " + GetRecordDesc(existingRecord));
                }

                // Check model major record if it is addon node and weight slider is enabled
                string newMeshFile = modelUse.MeshFile;
                if (existingRecord is IArmorAddonGetter armorAddonRec)
                {
                    // if weight slider is enabled, do not update the file if it is either _1 or _0 variant
                    if (((modelUse.SubModel == "MALE" || modelUse.SubModel == "1STMALE") && armorAddonRec.WeightSliderEnabled.Male) ||
                        ((modelUse.SubModel == "FEMALE" || modelUse.SubModel == "1STFEMALE") && armorAddonRec.WeightSliderEnabled.Female))
                    {
                        string existingFile = GamePaths.Of(matchExistingElem.File);
                        // add other variant to check list
                        if (existingFile.EndsWith("_0.nif", StringComparison.OrdinalIgnoreCase) && newMeshFile.EndsWith("_1.nif", StringComparison.OrdinalIgnoreCase))
                        {
                            newMeshFile = string.Concat(newMeshFile.AsSpan(0, newMeshFile.Length - 6), "_0.nif");
                        }
                        else if (existingFile.EndsWith("_1.nif", StringComparison.OrdinalIgnoreCase) && newMeshFile.EndsWith("_0.nif", StringComparison.OrdinalIgnoreCase))
                        {
                            newMeshFile = string.Concat(newMeshFile.AsSpan(0, newMeshFile.Length - 6), "_1.nif");
                        }
                    }
                }

                // Create dictionary of old alternate texture idx to buffer entry
                Dictionary<int, PGMutagenBuffers.AlternateTexture> altTexDict = [];
                for (int j = 0; j < modelUse.AlternateTexturesLength; j++)
                {
                    var curAltTex = modelUse.AlternateTextures(j);
                    if (!curAltTex.HasValue)
                    {
                        continue;
                    }

                    altTexDict[curAltTex.Value.SlotId] = curAltTex.Value;
                }

                // Determine whether this use changes anything BEFORE copying the record: deep copying a record is
                // expensive and most uses (base meshes that keep their path and texture sets) change nothing
                bool needsChange = !string.Equals(GamePaths.Of(matchExistingElem.File), newMeshFile, StringComparison.OrdinalIgnoreCase);
                if (!needsChange && matchExistingElem.AlternateTextures is not null)
                {
                    foreach (var curAltTex in matchExistingElem.AlternateTextures)
                    {
                        if (!altTexDict.TryGetValue(curAltTex.Index, out var bufAltTex))
                        {
                            continue;
                        }

                        if (curAltTex.Index != bufAltTex.SlotIdNew)
                        {
                            needsChange = true;
                            break;
                        }

                        if (bufAltTex.Slots is null || !bufAltTex.Slots.HasValue || bufAltTex.Slots.Value.TexturesLength != 8)
                        {
                            continue;
                        }

                        string[] existingTextures;
                        if (Env.LinkCache.TryResolve<ITextureSetGetter>(curAltTex.NewTexture.FormKey, out var existingTXSTRec))
                        {
                            existingTextures = GetTextureSet(existingTXSTRec);
                        }
                        else
                        {
                            existingTextures = [.. Enumerable.Repeat(string.Empty, 8)];
                        }

                        if (!existingTextures.SequenceEqual(GetBufferTextureSet(bufAltTex), StringComparer.OrdinalIgnoreCase))
                        {
                            needsChange = true;
                            break;
                        }
                    }
                }

                if (!needsChange)
                {
                    // nothing to do for this use
                    continue;
                }

                var modRecord = GetMutableRecord(searchFormKey, existingRecord);
                if (modRecord is null)
                {
                    // invalid record, skip
                    continue;
                }

                // Find model record to modify
                var matchModElem = GetModelElemBySubModel(modRecord, modelUse.SubModel);
                if (matchModElem is null)
                {
                    throw new Exception("Failed to find submodel: " + modelUse.SubModel + " in record: " + GetRecordDesc(existingRecord));
                }

                // Actual changes starting
                bool changed = false;

                // Mesh path
                if (!string.Equals(GamePaths.Of(matchExistingElem.File), newMeshFile, StringComparison.OrdinalIgnoreCase))
                {
                    // Change mesh path
                    matchModElem.File = RemovePrefixIfExists("meshes\\", newMeshFile);
                    changed = true;
                }

                if (matchExistingElem.AlternateTextures is not null && matchModElem.AlternateTextures is not null)
                {
                    // Loop through existing alternate textures
                    for (int j = 0; j < matchModElem.AlternateTextures.Count; j++)
                    {
                        var curAltTex = matchModElem.AlternateTextures[j];
                        if (!altTexDict.ContainsKey(curAltTex.Index))
                        {
                            continue;
                        }

                        // Found matching alternate texture, update it if required
                        var bufAltTex = altTexDict[curAltTex.Index];

                        // Index
                        var newAltTex = bufAltTex.SlotIdNew;
                        if (curAltTex.Index != newAltTex)
                        {
                            changed = true;
                            if (newAltTex == -1)
                            {
                                // delete the alternate texture
                                matchModElem.AlternateTextures.RemoveAt(j);
                                j--;
                                continue;
                            }

                            // Change index
                            matchModElem.AlternateTextures[j].Index = newAltTex;
                        }

                        // Find new texture set
                        if (bufAltTex.Slots is null || !bufAltTex.Slots.HasValue || bufAltTex.Slots.Value.TexturesLength != 8)
                        {
                            // No texture set, skip
                            continue;
                        }

                        // get texture set array from buffer
                        string[] bufTextures = GetBufferTextureSet(bufAltTex);

                        string[] existingTextures;
                        // find existing texture set record
                        if (Env.LinkCache.TryResolve<ITextureSetGetter>(curAltTex.NewTexture.FormKey, out var existingTXSTRec))
                        {
                            existingTextures = GetTextureSet(existingTXSTRec);
                        }
                        else
                        {
                            existingTextures = [.. Enumerable.Repeat(string.Empty, 8)];
                        }

                        // check if textures are different
                        if (existingTextures.SequenceEqual(bufTextures, StringComparer.OrdinalIgnoreCase))
                        {
                            continue;
                        }

                        // Textures are different, we need to find or create a new texture set record
                        changed = true;
                        if (NewTextureSets.TryGetValue(bufTextures, out Tuple<ITextureSet, bool>? existingTXSTTuple))
                        {
                            // already exists, just use that
                            matchModElem.AlternateTextures[j].NewTexture.FormKey = existingTXSTTuple.Item1.FormKey;
                            RememberTextureSetOrigin(existingTXSTTuple.Item1.FormKey, matchExistingElem, bufAltTex.SlotId);

                            // Update usage flag
                            if (!existingTXSTTuple.Item2)
                            {
                                NewTextureSets[bufTextures] = new Tuple<ITextureSet, bool>(existingTXSTTuple.Item1, true);
                            }
                        }
                        else
                        {
                            // Create a new texture set record
                            var newFormKey = new FormKey(OutMod.ModKey, GetLowestAvailableFormID());
                            // find filename of diffuse texture (just .dds file no path), also remove extension
                            var diffuseTex = bufTextures[0].IsNullOrEmpty() ? "" : GamePaths.FileNameWithoutExtension(bufTextures[0]);
                            var formIDHex = newFormKey.ID.ToString("X6");
                            var newEDID = "PG_";
                            if (!diffuseTex.IsNullOrEmpty())
                            {
                                newEDID += diffuseTex + "_" + formIDHex;
                            }
                            else
                            {
                                newEDID += formIDHex;
                            }

                            var newTXSTObj = new TextureSet(newFormKey, Env.GameRelease.ToSkyrimRelease())
                            {
                                Diffuse = bufTextures[0].IsNullOrEmpty() ? null : RemovePrefixIfExists("textures\\", bufTextures[0]),
                                NormalOrGloss = bufTextures[1].IsNullOrEmpty() ? null : RemovePrefixIfExists("textures\\", bufTextures[1]),
                                GlowOrDetailMap = bufTextures[2].IsNullOrEmpty() ? null : RemovePrefixIfExists("textures\\", bufTextures[2]),
                                Height = bufTextures[3].IsNullOrEmpty() ? null : RemovePrefixIfExists("textures\\", bufTextures[3]),
                                Environment = bufTextures[4].IsNullOrEmpty() ? null : RemovePrefixIfExists("textures\\", bufTextures[4]),
                                EnvironmentMaskOrSubsurfaceTint = bufTextures[5].IsNullOrEmpty() ? null : RemovePrefixIfExists("textures\\", bufTextures[5]),
                                Multilayer = bufTextures[6].IsNullOrEmpty() ? null : RemovePrefixIfExists("textures\\", bufTextures[6]),
                                BacklightMaskOrSpecular = bufTextures[7].IsNullOrEmpty() ? null : RemovePrefixIfExists("textures\\", bufTextures[7]),
                                EditorID = newEDID
                            };

                            // Add to output mod
                            OutMod.TextureSets.Add(newTXSTObj);
                            allocatedFormIDs.Add(newFormKey.ID);
                            lastUsedFormID = newFormKey.ID;

                            // Add to dictionary
                            NewTextureSets[bufTextures] = new Tuple<ITextureSet, bool>(newTXSTObj, true);

                            // Update formkey
                            matchModElem.AlternateTextures[j].NewTexture.FormKey = newFormKey;
                            RememberTextureSetOrigin(newFormKey, matchExistingElem, bufAltTex.SlotId);
                        }
                    }
                }

                // add to modified records only if something has changed
                if (changed)
                {
                    ModifiedRecords[searchFormKey] = modRecord;
                    RememberStockModel(searchFormKey, modelUse.SubModel, matchExistingElem);
                }
            }
        }
        catch (Exception ex)
        {
            ExceptionHandler.SetLastException(ex);
        }
    }

    [UnmanagedCallersOnly(EntryPoint = "SetObjectBounds", CallConvs = [typeof(CallConvCdecl)])]
    public static unsafe void SetObjectBounds(
      [DNNE.C99Type("const unsigned int")] uint length,
      [DNNE.C99Type("const uint8_t*")] byte* bufferPtr)
    {
        try
        {
            if (Env is null)
            {
                throw new Exception("Initialize must be called before SetObjectBounds");
            }

            if (OutMod is null)
            {
                throw new Exception("OutMod is null in SetObjectBounds");
            }

            if (length == 0 || bufferPtr == null)
            {
                return;
            }

            // Convert bufferPtr to span
            Span<byte> bufferSpan = new(bufferPtr, (int)length);

            // Load onto buffer
            var buffer = new ByteBuffer(bufferSpan.ToArray());
            var objectBoundsUpdates = PGMutagenBuffers.ObjectBoundsUpdates.GetRootAsObjectBoundsUpdates(buffer);

            // Loop through each update
            for (int i = 0; i < objectBoundsUpdates.UpdatesLength; i++)
            {
                var updateContainer = objectBoundsUpdates.Updates(i);
                if (!updateContainer.HasValue)
                {
                    continue;
                }

                var update = updateContainer.Value;
                var searchFormKey = new FormKey(update.ModName, update.FormId);

                // Find winning record for this formkey
                if (!ResolveModelRecord(searchFormKey, out var existingRecord))
                {
                    throw new Exception("Failed to resolve model record for formkey: " + searchFormKey);
                }

                // Only trees and grass get a recalculated OBND: TexGen reads it for their LOD billboards. For the other
                // record types the vanilla OBND is often authored differently from the geometry (statics, furniture,
                // activators, moveable statics), so it is left alone.
                if (existingRecord is not (ITreeGetter or IGrassGetter)
                    || existingRecord is not IObjectBoundedGetter existingBoundedRecord)
                {
                    continue;
                }

                var newBounds = new ObjectBounds
                {
                    First = new P3Int16(update.XMin, update.YMin, update.ZMin),
                    Second = new P3Int16(update.XMax, update.YMax, update.ZMax),
                };

                var existingBounds = existingBoundedRecord.ObjectBounds;
                if (existingBounds.First.Equals(newBounds.First) && existingBounds.Second.Equals(newBounds.Second))
                {
                    // Nothing to do for this record.
                    continue;
                }

                var modRecord = GetMutableRecord(searchFormKey, existingRecord);
                if (modRecord is null)
                {
                    // invalid record, skip
                    continue;
                }

                // A copy of an IObjectBoundedGetter record is an IObjectBounded one, anything else is a bug.
                var modBoundedRecord = (IObjectBounded)modRecord;
                modBoundedRecord.ObjectBounds = newBounds;
                ModifiedRecords[searchFormKey] = modRecord;
            }
        }
        catch (Exception ex)
        {
            ExceptionHandler.SetLastException(ex);
        }
    }

    // Writes the stock records file for PGLite: every record model whose written model differs from the stock one, with
    // both states, and the stock texture set every created texture set replaced. The file is always written, so an
    // output with no record changes still carries it.
    [UnmanagedCallersOnly(EntryPoint = "SaveStockRecords", CallConvs = [typeof(CallConvCdecl)])]
    public static void SaveStockRecords([DNNE.C99Type("const char16_t*")] IntPtr filePathPtr)
    {
        try
        {
            if (Env is null || OutMod is null)
            {
                throw new Exception("Initialize must be called before SaveStockRecords");
            }

            string filePath = Marshal.PtrToStringUni(filePathPtr) ?? string.Empty;

            // In a fixed order, so two runs over the same load order write the same file.
            var entries = new List<(FormKey FormKey, string SubModel, StockModel Stock, IModelGetter Patched)>();
            foreach (var (formKey, models) in StockModels)
            {
                if (!ModifiedRecords.TryGetValue(formKey, out var modifiedRecord) || modifiedRecord is null)
                {
                    continue;
                }

                foreach (var (subModel, stock) in models)
                {
                    IModelGetter? patched = GetModelElemBySubModel(modifiedRecord, subModel);
                    if (patched is null || IsSameModel(stock, patched))
                    {
                        continue;
                    }

                    entries.Add((formKey, subModel, stock, patched));
                }
            }

            entries.Sort((a, b) =>
            {
                int byPlugin = string.Compare(a.FormKey.ModKey.FileName, b.FormKey.ModKey.FileName, StringComparison.OrdinalIgnoreCase);
                if (byPlugin != 0)
                {
                    return byPlugin;
                }

                int byID = a.FormKey.ID.CompareTo(b.FormKey.ID);
                if (byID != 0)
                {
                    return byID;
                }

                return string.Compare(a.SubModel, b.SubModel, StringComparison.Ordinal);
            });

            using var stream = File.Create(filePath);
            using var writer = new Utf8JsonWriter(stream, new JsonWriterOptions { Indented = true });
            writer.WriteStartObject();
            writer.WriteNumber("version", StockRecordsVersion);

            writer.WriteStartArray("records");
            foreach (var (formKey, subModel, stock, patched) in entries)
            {
                writer.WriteStartObject();
                writer.WriteString("plugin", formKey.ModKey.FileName);
                writer.WriteNumber("formid", formKey.ID);
                writer.WriteString("submodel", subModel);
                writer.WritePropertyName("stock");
                WriteStockModel(writer, stock);
                writer.WritePropertyName("patched");
                WriteStockModel(writer, StockModelOf(patched));
                writer.WriteEndObject();
            }
            writer.WriteEndArray();

            writer.WriteStartArray("texturesets");
            foreach (var (id, stock) in TextureSetOrigins.OrderBy(x => x.Key))
            {
                writer.WriteStartObject();
                writer.WriteNumber("formid", id);
                writer.WriteString("stockplugin", stock.ModKey.FileName);
                writer.WriteNumber("stockformid", stock.ID);
                writer.WriteEndObject();
            }
            writer.WriteEndArray();

            writer.WriteEndObject();
            writer.Flush();

            MessageHandler.Log($"Wrote the stock records of {entries.Count} record models and {TextureSetOrigins.Count} texture sets", 2);
        }
        catch (Exception ex)
        {
            ExceptionHandler.SetLastException(ex);
        }
    }

    //
    // Helpers
    //

    private static void WriteStockModel(Utf8JsonWriter writer, StockModel model)
    {
        writer.WriteStartObject();
        writer.WriteString("model", model.File);
        writer.WriteStartArray("alternatetextures");
        foreach (var altTex in model.AlternateTextures)
        {
            writer.WriteStartObject();
            writer.WriteString("name", altTex.Name);
            writer.WriteNumber("index", altTex.Index);
            writer.WriteString("plugin", altTex.TextureSet.ModKey.FileName);
            writer.WriteNumber("formid", altTex.TextureSet.ID);
            writer.WriteEndObject();
        }
        writer.WriteEndArray();
        writer.WriteEndObject();
    }

    private static StockModel StockModelOf(IModelGetter model)
    {
        var alternateTextures = new List<StockAlternateTexture>();
        if (model.AlternateTextures is not null)
        {
            foreach (var altTex in model.AlternateTextures)
            {
                alternateTextures.Add(new StockAlternateTexture(altTex.Name, altTex.Index, altTex.NewTexture.FormKey));
            }
        }

        // As the plugins store the path, without the Meshes folder Mutagen's data relative path puts in front of it.
        return new StockModel(RemovePrefixIfExists("meshes\\", GamePaths.Of(model.File)), alternateTextures);
    }

    private static bool IsSameModel(StockModel stock, IModelGetter patched)
    {
        var patchedModel = StockModelOf(patched);
        if (!string.Equals(stock.File, patchedModel.File, StringComparison.OrdinalIgnoreCase)
            || stock.AlternateTextures.Count != patchedModel.AlternateTextures.Count)
        {
            return false;
        }

        for (int i = 0; i < stock.AlternateTextures.Count; i++)
        {
            if (stock.AlternateTextures[i].Index != patchedModel.AlternateTextures[i].Index
                || stock.AlternateTextures[i].TextureSet != patchedModel.AlternateTextures[i].TextureSet)
            {
                return false;
            }
        }

        return true;
    }

    // The stock state of a record model is the winning record's, before any change: captured once per record model.
    private static void RememberStockModel(FormKey formKey, string subModel, IModelGetter stockElem)
    {
        if (!StockModels.TryGetValue(formKey, out var models))
        {
            models = [];
            StockModels[formKey] = models;
        }

        if (!models.ContainsKey(subModel))
        {
            models[subModel] = StockModelOf(stockElem);
        }
    }

    // The stock texture set of the entry a created texture set replaces, by the entry's original 3D index; the first
    // record that uses a created set names its origin.
    private static void RememberTextureSetOrigin(FormKey newTextureSet, IModelGetter stockElem, int slotId)
    {
        if (TextureSetOrigins.ContainsKey(newTextureSet.ID) || stockElem.AlternateTextures is null)
        {
            return;
        }

        foreach (var altTex in stockElem.AlternateTextures)
        {
            if (altTex.Index == slotId)
            {
                TextureSetOrigins[newTextureSet.ID] = altTex.NewTexture.FormKey;
                return;
            }
        }
    }

    private static SkyrimMod GetModToAdd(IMajorRecord majorRecord)
    {
        if (Env is null)
        {
            throw new Exception("Initialize must be called before getModToAdd");
        }

        // curMasterList is the masters needed for the current record (including the record itself)
        var curMasterList = majorRecord.EnumerateFormLinks().Select(x => x.FormKey.ModKey).ToHashSet();
        curMasterList.Add(majorRecord.FormKey.ModKey);

        // check if this modkey is in any of the existing output plugins
        for (int i = 0; i < OutputSplitMods.Count; i++)
        {
            // check if curMasterList is a subset of the masters in the current plugin
            if (curMasterList.IsSubsetOf(OutputMasterTracker[i]))
            {
                // if it is, the current plugin can be used as there is no other masters to add
                return OutputSplitMods[i];
            }

            // check what the result would be if we added the current record's modkey to the plugin
            var newMasterList = new HashSet<ModKey>(OutputMasterTracker[i]);
            newMasterList.UnionWith(curMasterList);
            if (newMasterList.Count < 254)
            {
                // If the new master list is still less than 254, then we can use it
                // We must update the master list of the current plugin for next loop
                OutputMasterTracker[i] = newMasterList;
                return OutputSplitMods[i];
            }
        }

        // we need to create a new plugin
        var newPluginIndex = OutputSplitMods.Count + 1;
        var newPluginName = "PG_" + newPluginIndex + ".esp";
        var newMod = new SkyrimMod(newPluginName, GameType);

        // add the new modkey to the new plugin
        OutputMasterTracker.Add(curMasterList);
        OutputSplitMods.Add(newMod);

        return OutputSplitMods[newPluginIndex - 1];
    }

    private static List<Tuple<IModelGetter, string>> GetModelElems(IMajorRecordGetter Rec)
    {
        // Will store models to check later
        List<Tuple<IModelGetter, string>> ModelRecs = [];

        // Figure out special cases for nested models
        if (Rec is IArmorGetter armorObj && armorObj.WorldModel is not null)
        {
            if (armorObj.WorldModel.Male is not null && armorObj.WorldModel.Male.Model is not null)
            {
                ModelRecs.Add(new Tuple<IModelGetter, string>(armorObj.WorldModel.Male.Model, "MALE"));
            }

            if (armorObj.WorldModel.Female is not null && armorObj.WorldModel.Female.Model is not null)
            {
                ModelRecs.Add(new Tuple<IModelGetter, string>(armorObj.WorldModel.Female.Model, "FEMALE"));
            }

            if (armorObj.Destructible is not null && armorObj.Destructible.Stages is not null)
            {
                AddDestructibleStages(armorObj.Destructible.Stages, ModelRecs);
            }

            return ModelRecs;
        }
        else if (Rec is IArmorAddonGetter armorAddonObj)
        {
            if (armorAddonObj.WorldModel is not null)
            {
                if (armorAddonObj.WorldModel.Male is not null)
                {
                    ModelRecs.Add(new Tuple<IModelGetter, string>(armorAddonObj.WorldModel.Male, "MALE"));
                }

                if (armorAddonObj.WorldModel.Female is not null)
                {
                    ModelRecs.Add(new Tuple<IModelGetter, string>(armorAddonObj.WorldModel.Female, "FEMALE"));
                }
            }

            if (armorAddonObj.FirstPersonModel is not null)
            {
                if (armorAddonObj.FirstPersonModel.Male is not null)
                {
                    ModelRecs.Add(new Tuple<IModelGetter, string>(armorAddonObj.FirstPersonModel.Male, "1STMALE"));
                }

                if (armorAddonObj.FirstPersonModel.Female is not null)
                {
                    ModelRecs.Add(new Tuple<IModelGetter, string>(armorAddonObj.FirstPersonModel.Female, "1STFEMALE"));
                }
            }

            return ModelRecs;
        }

        if (Rec is IModeledGetter modeledObj && modeledObj.Model is not null)
        {
            ModelRecs.Add(new Tuple<IModelGetter, string>(modeledObj.Model, "MODL"));
        }

        // Deal with destructibles
        if (Rec is IAmmunitionGetter ammoObj && ammoObj.Destructible is not null && ammoObj.Destructible.Stages is not null)
        {
            AddDestructibleStages(ammoObj.Destructible.Stages, ModelRecs);
        }
        else if (Rec is IActivatorGetter activatorObj && activatorObj.Destructible is not null && activatorObj.Destructible.Stages is not null)
        {
            AddDestructibleStages(activatorObj.Destructible.Stages, ModelRecs);
        }
        else if (Rec is IBookGetter bookObj && bookObj.Destructible is not null && bookObj.Destructible.Stages is not null)
        {
            AddDestructibleStages(bookObj.Destructible.Stages, ModelRecs);
        }
        else if (Rec is IContainerGetter containerObj && containerObj.Destructible is not null && containerObj.Destructible.Stages is not null)
        {
            AddDestructibleStages(containerObj.Destructible.Stages, ModelRecs);
        }
        else if (Rec is IDoorGetter doorObj && doorObj.Destructible is not null && doorObj.Destructible.Stages is not null)
        {
            AddDestructibleStages(doorObj.Destructible.Stages, ModelRecs);
        }
        else if (Rec is IFloraGetter floraObj && floraObj.Destructible is not null && floraObj.Destructible.Stages is not null)
        {
            AddDestructibleStages(floraObj.Destructible.Stages, ModelRecs);
        }
        else if (Rec is IFurnitureGetter furnitureObj && furnitureObj.Destructible is not null && furnitureObj.Destructible.Stages is not null)
        {
            AddDestructibleStages(furnitureObj.Destructible.Stages, ModelRecs);
        }
        else if (Rec is IIngestibleGetter ingestibleObj && ingestibleObj.Destructible is not null && ingestibleObj.Destructible.Stages is not null)
        {
            AddDestructibleStages(ingestibleObj.Destructible.Stages, ModelRecs);
        }
        else if (Rec is IIngredientGetter ingredientObj && ingredientObj.Destructible is not null && ingredientObj.Destructible.Stages is not null)
        {
            AddDestructibleStages(ingredientObj.Destructible.Stages, ModelRecs);
        }
        else if (Rec is IKeyGetter keyObj && keyObj.Destructible is not null && keyObj.Destructible.Stages is not null)
        {
            AddDestructibleStages(keyObj.Destructible.Stages, ModelRecs);
        }
        else if (Rec is ILightGetter lightObj && lightObj.Destructible is not null && lightObj.Destructible.Stages is not null)
        {
            AddDestructibleStages(lightObj.Destructible.Stages, ModelRecs);
        }
        else if (Rec is IMiscItemGetter miscObj && miscObj.Destructible is not null && miscObj.Destructible.Stages is not null)
        {
            AddDestructibleStages(miscObj.Destructible.Stages, ModelRecs);
        }
        else if (Rec is IMoveableStaticGetter moveableStaticObj && moveableStaticObj.Destructible is not null && moveableStaticObj.Destructible.Stages is not null)
        {
            AddDestructibleStages(moveableStaticObj.Destructible.Stages, ModelRecs);
        }
        else if (Rec is IProjectileGetter projectileObj && projectileObj.Destructible is not null && projectileObj.Destructible.Stages is not null)
        {
            AddDestructibleStages(projectileObj.Destructible.Stages, ModelRecs);
        }
        else if (Rec is IScrollGetter scrollObj && scrollObj.Destructible is not null && scrollObj.Destructible.Stages is not null)
        {
            AddDestructibleStages(scrollObj.Destructible.Stages, ModelRecs);
        }
        else if (Rec is ISoulGemGetter soulGemObj && soulGemObj.Destructible is not null && soulGemObj.Destructible.Stages is not null)
        {
            AddDestructibleStages(soulGemObj.Destructible.Stages, ModelRecs);
        }
        else if (Rec is ITalkingActivatorGetter talkingActivatorObj && talkingActivatorObj.Destructible is not null && talkingActivatorObj.Destructible.Stages is not null)
        {
            AddDestructibleStages(talkingActivatorObj.Destructible.Stages, ModelRecs);
        }
        else if (Rec is IWeaponGetter weaponObj && weaponObj.Destructible is not null && weaponObj.Destructible.Stages is not null)
        {
            AddDestructibleStages(weaponObj.Destructible.Stages, ModelRecs);
        }

        return ModelRecs;
    }

    private static void AddDestructibleStages(IReadOnlyList<IDestructionStageGetter> stages, List<Tuple<IModelGetter, string>> ModelRecs)
    {
        for (int i = 0; i < stages.Count; i++)
        {
            var stage = stages[i];
            if (stage.Model is not null)
            {
                ModelRecs.Add(new Tuple<IModelGetter, string>(stage.Model, $"DMDL{i}"));
            }
        }
    }

    private static List<Tuple<IModel, string>> GetModelElems(IMajorRecord Rec)
    {
        // Will store models to check later
        List<Tuple<IModel, string>> ModelRecs = [];

        // Figure out special cases for nested models
        if (Rec is IArmor armorObj && armorObj.WorldModel is not null)
        {
            if (armorObj.WorldModel.Male is not null && armorObj.WorldModel.Male.Model is not null)
            {
                ModelRecs.Add(new Tuple<IModel, string>(armorObj.WorldModel.Male.Model, "MALE"));
            }

            if (armorObj.WorldModel.Female is not null && armorObj.WorldModel.Female.Model is not null)
            {
                ModelRecs.Add(new Tuple<IModel, string>(armorObj.WorldModel.Female.Model, "FEMALE"));
            }

            if (armorObj.Destructible is not null && armorObj.Destructible.Stages is not null)
            {
                AddDestructibleStages(armorObj.Destructible.Stages, ModelRecs);
            }

            return ModelRecs;
        }

        if (Rec is IArmorAddon armorAddonObj)
        {
            if (armorAddonObj.WorldModel is not null)
            {
                if (armorAddonObj.WorldModel.Male is not null)
                {
                    ModelRecs.Add(new Tuple<IModel, string>(armorAddonObj.WorldModel.Male, "MALE"));
                }

                if (armorAddonObj.WorldModel.Female is not null)
                {
                    ModelRecs.Add(new Tuple<IModel, string>(armorAddonObj.WorldModel.Female, "FEMALE"));
                }
            }

            if (armorAddonObj.FirstPersonModel is not null)
            {
                if (armorAddonObj.FirstPersonModel.Male is not null)
                {
                    ModelRecs.Add(new Tuple<IModel, string>(armorAddonObj.FirstPersonModel.Male, "1STMALE"));
                }

                if (armorAddonObj.FirstPersonModel.Female is not null)
                {
                    ModelRecs.Add(new Tuple<IModel, string>(armorAddonObj.FirstPersonModel.Female, "1STFEMALE"));
                }
            }

            return ModelRecs;
        }

        if (Rec is IModeled modeledObj && modeledObj.Model is not null)
        {
            ModelRecs.Add(new Tuple<IModel, string>(modeledObj.Model, "MODL"));
        }

        // Deal with destructibles
        if (Rec is IAmmunition ammoObj && ammoObj.Destructible is not null && ammoObj.Destructible.Stages is not null)
        {
            AddDestructibleStages(ammoObj.Destructible.Stages, ModelRecs);
        }
        else if (Rec is IActivator activatorObj && activatorObj.Destructible is not null && activatorObj.Destructible.Stages is not null)
        {
            AddDestructibleStages(activatorObj.Destructible.Stages, ModelRecs);
        }
        else if (Rec is IBook bookObj && bookObj.Destructible is not null && bookObj.Destructible.Stages is not null)
        {
            AddDestructibleStages(bookObj.Destructible.Stages, ModelRecs);
        }
        else if (Rec is IContainer containerObj && containerObj.Destructible is not null && containerObj.Destructible.Stages is not null)
        {
            AddDestructibleStages(containerObj.Destructible.Stages, ModelRecs);
        }
        else if (Rec is IDoor doorObj && doorObj.Destructible is not null && doorObj.Destructible.Stages is not null)
        {
            AddDestructibleStages(doorObj.Destructible.Stages, ModelRecs);
        }
        else if (Rec is IFlora floraObj && floraObj.Destructible is not null && floraObj.Destructible.Stages is not null)
        {
            AddDestructibleStages(floraObj.Destructible.Stages, ModelRecs);
        }
        else if (Rec is IFurniture furnitureObj && furnitureObj.Destructible is not null && furnitureObj.Destructible.Stages is not null)
        {
            AddDestructibleStages(furnitureObj.Destructible.Stages, ModelRecs);
        }
        else if (Rec is IIngestible ingestibleObj && ingestibleObj.Destructible is not null && ingestibleObj.Destructible.Stages is not null)
        {
            AddDestructibleStages(ingestibleObj.Destructible.Stages, ModelRecs);
        }
        else if (Rec is IIngredient ingredientObj && ingredientObj.Destructible is not null && ingredientObj.Destructible.Stages is not null)
        {
            AddDestructibleStages(ingredientObj.Destructible.Stages, ModelRecs);
        }
        else if (Rec is IKey keyObj && keyObj.Destructible is not null && keyObj.Destructible.Stages is not null)
        {
            AddDestructibleStages(keyObj.Destructible.Stages, ModelRecs);
        }
        else if (Rec is ILight lightObj && lightObj.Destructible is not null && lightObj.Destructible.Stages is not null)
        {
            AddDestructibleStages(lightObj.Destructible.Stages, ModelRecs);
        }
        else if (Rec is IMiscItem miscObj && miscObj.Destructible is not null && miscObj.Destructible.Stages is not null)
        {
            AddDestructibleStages(miscObj.Destructible.Stages, ModelRecs);
        }
        else if (Rec is IMoveableStatic moveableStaticObj && moveableStaticObj.Destructible is not null && moveableStaticObj.Destructible.Stages is not null)
        {
            AddDestructibleStages(moveableStaticObj.Destructible.Stages, ModelRecs);
        }
        else if (Rec is IProjectile projectileObj && projectileObj.Destructible is not null && projectileObj.Destructible.Stages is not null)
        {
            AddDestructibleStages(projectileObj.Destructible.Stages, ModelRecs);
        }
        else if (Rec is IScroll scrollObj && scrollObj.Destructible is not null && scrollObj.Destructible.Stages is not null)
        {
            AddDestructibleStages(scrollObj.Destructible.Stages, ModelRecs);
        }
        else if (Rec is ISoulGem soulGemObj && soulGemObj.Destructible is not null && soulGemObj.Destructible.Stages is not null)
        {
            AddDestructibleStages(soulGemObj.Destructible.Stages, ModelRecs);
        }
        else if (Rec is ITalkingActivator talkingActivatorObj && talkingActivatorObj.Destructible is not null && talkingActivatorObj.Destructible.Stages is not null)
        {
            AddDestructibleStages(talkingActivatorObj.Destructible.Stages, ModelRecs);
        }
        else if (Rec is IWeapon weaponObj && weaponObj.Destructible is not null && weaponObj.Destructible.Stages is not null)
        {
            AddDestructibleStages(weaponObj.Destructible.Stages, ModelRecs);
        }

        return ModelRecs;
    }

    private static void AddDestructibleStages(ExtendedList<DestructionStage> stages, List<Tuple<IModel, string>> ModelRecs)
    {
        for (int i = 0; i < stages.Count; i++)
        {
            var stage = stages[i];
            if (stage.Model is not null)
            {
                ModelRecs.Add(new Tuple<IModel, string>(stage.Model, $"DMDL{i}"));
            }
        }
    }

    private static IModel? GetModelElemBySubModel(IMajorRecord Rec, string SubModel)
    {
        var ModelRecs = GetModelElems(Rec);

        foreach (var modelRec in ModelRecs)
        {
            if (modelRec.Item2 == SubModel)
            {
                return modelRec.Item1;
            }
        }

        return null;
    }

    private static IModelGetter? GetModelElemBySubModel(IMajorRecordGetter Rec, string SubModel)
    {
        var ModelRecs = GetModelElems(Rec);

        foreach (var modelRec in ModelRecs)
        {
            if (modelRec.Item2 == SubModel)
            {
                return modelRec.Item1;
            }
        }

        return null;
    }

    private static IEnumerable<IMajorRecordGetter> EnumerateModelRecords()
    {
        if (Env is null)
        {
            return [];
        }

        return Env.LoadOrder.PriorityOrder.Activator().WinningOverrides()
                .Concat<IMajorRecordGetter>(Env.LoadOrder.PriorityOrder.AddonNode().WinningOverrides())
                .Concat(Env.LoadOrder.PriorityOrder.Ammunition().WinningOverrides())
                .Concat(Env.LoadOrder.PriorityOrder.AnimatedObject().WinningOverrides())
                .Concat(Env.LoadOrder.PriorityOrder.Armor().WinningOverrides())
                .Concat(Env.LoadOrder.PriorityOrder.ArmorAddon().WinningOverrides())
                .Concat(Env.LoadOrder.PriorityOrder.ArtObject().WinningOverrides())
                .Concat(Env.LoadOrder.PriorityOrder.BodyPartData().WinningOverrides())
                .Concat(Env.LoadOrder.PriorityOrder.Book().WinningOverrides())
                .Concat(Env.LoadOrder.PriorityOrder.CameraShot().WinningOverrides())
                .Concat(Env.LoadOrder.PriorityOrder.Climate().WinningOverrides())
                .Concat(Env.LoadOrder.PriorityOrder.Container().WinningOverrides())
                .Concat(Env.LoadOrder.PriorityOrder.Door().WinningOverrides())
                .Concat(Env.LoadOrder.PriorityOrder.Explosion().WinningOverrides())
                .Concat(Env.LoadOrder.PriorityOrder.Flora().WinningOverrides())
                .Concat(Env.LoadOrder.PriorityOrder.Furniture().WinningOverrides())
                .Concat(Env.LoadOrder.PriorityOrder.Grass().WinningOverrides())
                .Concat(Env.LoadOrder.PriorityOrder.Hazard().WinningOverrides())
                .Concat(Env.LoadOrder.PriorityOrder.HeadPart().WinningOverrides())
                .Concat(Env.LoadOrder.PriorityOrder.IdleMarker().WinningOverrides())
                .Concat(Env.LoadOrder.PriorityOrder.Impact().WinningOverrides())
                .Concat(Env.LoadOrder.PriorityOrder.Ingestible().WinningOverrides())
                .Concat(Env.LoadOrder.PriorityOrder.Ingredient().WinningOverrides())
                .Concat(Env.LoadOrder.PriorityOrder.Key().WinningOverrides())
                .Concat(Env.LoadOrder.PriorityOrder.LeveledNpc().WinningOverrides())
                .Concat(Env.LoadOrder.PriorityOrder.Light().WinningOverrides())
                .Concat(Env.LoadOrder.PriorityOrder.MaterialObject().WinningOverrides())
                .Concat(Env.LoadOrder.PriorityOrder.MiscItem().WinningOverrides())
                .Concat(Env.LoadOrder.PriorityOrder.MoveableStatic().WinningOverrides())
                .Concat(Env.LoadOrder.PriorityOrder.Projectile().WinningOverrides())
                .Concat(Env.LoadOrder.PriorityOrder.Scroll().WinningOverrides())
                .Concat(Env.LoadOrder.PriorityOrder.SoulGem().WinningOverrides())
                .Concat(Env.LoadOrder.PriorityOrder.Static().WinningOverrides())
                .Concat(Env.LoadOrder.PriorityOrder.TalkingActivator().WinningOverrides())
                .Concat(Env.LoadOrder.PriorityOrder.Tree().WinningOverrides())
                .Concat(Env.LoadOrder.PriorityOrder.Weapon().WinningOverrides());
    }

    private static IEnumerable<IMajorRecordGetter> EnumerateModelRecordsSafe()
    {
        using (var enumerator = EnumerateModelRecords().GetEnumerator())
        {
            bool next = true;

            while (next)
            {
                try
                {
                    next = enumerator.MoveNext();
                }
                catch (RecordException ex)
                {
                    var innerEx = ex.InnerException;
                    if (innerEx is null)
                    {
                        MessageHandler.Log("Unknown error with mod " + ex.ModKey, 3);
                    }
                    else
                    {
                        MessageHandler.Log(innerEx.ToString(), 3);
                    }

                    continue;
                }

                if (next)
                    yield return enumerator.Current;
            }
        }
    }

    private static string[] GetBufferTextureSet(PGMutagenBuffers.AlternateTexture bufAltTex)
    {
        // caller guarantees Slots has a value with 8 textures
        var slots = bufAltTex.Slots!.Value;
        return
        [
            slots.Textures(0) ?? string.Empty,
            slots.Textures(1) ?? string.Empty,
            slots.Textures(2) ?? string.Empty,
            slots.Textures(3) ?? string.Empty,
            slots.Textures(4) ?? string.Empty,
            slots.Textures(5) ?? string.Empty,
            slots.Textures(6) ?? string.Empty,
            slots.Textures(7) ?? string.Empty
        ];
    }

    private static string[] GetTextureSet(ITextureSetGetter textureSet)
    {
        try
        {
            return
            [
                GamePaths.Of(textureSet.Diffuse).ToLowerInvariant(),
                GamePaths.Of(textureSet.NormalOrGloss).ToLowerInvariant(),
                GamePaths.Of(textureSet.GlowOrDetailMap).ToLowerInvariant(),
                GamePaths.Of(textureSet.Height).ToLowerInvariant(),
                GamePaths.Of(textureSet.Environment).ToLowerInvariant(),
                GamePaths.Of(textureSet.EnvironmentMaskOrSubsurfaceTint).ToLowerInvariant(),
                GamePaths.Of(textureSet.Multilayer).ToLowerInvariant(),
                GamePaths.Of(textureSet.BacklightMaskOrSpecular).ToLowerInvariant()
            ];
        }
        catch (Exception)
        {
            MessageHandler.Log("Unable to read texture set: " + GetRecordDesc(textureSet), 3);
            return [.. Enumerable.Repeat(string.Empty, 8)];
        }
    }

    private static string GetRecordDesc(IMajorRecordGetter rec)
    {
        return rec.FormKey.ModKey.FileName + " / " + rec.FormKey.ID.ToString("X6");
    }

    private static string GetRecordDesc(FormKey rec)
    {
        return rec.ModKey.FileName + " / " + rec.ID.ToString("X6");
    }

    private static string RemovePrefixIfExists(string prefix, string str)
    {
        if (str.StartsWith(prefix, StringComparison.OrdinalIgnoreCase))
        {
            return str[prefix.Length..];
        }
        return str;
    }

    private static string AddPrefixIfNotExists(string prefix, string str)
    {
        if (!str.StartsWith(prefix, StringComparison.OrdinalIgnoreCase))
        {
            return prefix + str;
        }
        return str;
    }

    private static uint GetLowestAvailableFormID()
    {
        for (uint id = lastUsedFormID + 1; id <= 0xFFFFFF; id++)
        {
            if (!allocatedFormIDs.Contains(id))
            {
                return id;
            }
        }

        throw new Exception("No available FormIDs left in plugin");
    }

    private static string GetXEditTypeFromType(IMajorRecordGetter rec)
    {
        if (rec is IActivatorGetter) return "ACTI";
        if (rec is IAmmunitionGetter) return "AMMO";
        if (rec is IAnimatedObjectGetter) return "ANIO";
        if (rec is IArmorGetter) return "ARMO";
        if (rec is IArmorAddonGetter) return "ARMA";
        if (rec is IArtObjectGetter) return "ARTO";
        if (rec is IBodyPartDataGetter) return "BPTD";
        if (rec is IBookGetter) return "BOOK";
        if (rec is ICameraShotGetter) return "CAMS";
        if (rec is IClimateGetter) return "CLMT";
        if (rec is IContainerGetter) return "CONT";
        if (rec is IDoorGetter) return "DOOR";
        if (rec is IExplosionGetter) return "EXPL";
        if (rec is IFloraGetter) return "FLOR";
        if (rec is IFurnitureGetter) return "FURN";
        if (rec is IGrassGetter) return "GRAS";
        if (rec is IHazardGetter) return "HAZD";
        if (rec is IHeadPartGetter) return "HDPT";
        if (rec is IIdleMarkerGetter) return "IDLM";
        if (rec is IImpactGetter) return "IPCT";
        if (rec is IIngestibleGetter) return "ALCH";
        if (rec is IIngredientGetter) return "INGR";
        if (rec is IKeyGetter) return "KEYM";
        if (rec is ILeveledNpcGetter) return "LVLN";
        if (rec is ILightGetter) return "LIGH";
        if (rec is IMaterialObjectGetter) return "MATO";
        if (rec is IMiscItemGetter) return "MISC";
        if (rec is IMoveableStaticGetter) return "MSTT";
        if (rec is IProjectileGetter) return "PROJ";
        if (rec is IScrollGetter) return "SCRL";
        if (rec is ISoulGemGetter) return "SLGM";
        if (rec is IStaticGetter) return "STAT";
        if (rec is ITalkingActivatorGetter) return "TACT";
        if (rec is ITreeGetter) return "TREE";
        if (rec is IWeaponGetter) return "WEAP";

        return "";
    }

    private static void SavePatchingBaselineFromCurrentOutMod()
    {
        if (OutMod is null)
        {
            throw new Exception("OutMod is null when saving baseline state");
        }

        InitialOutModTextureSets = [];
        foreach (var txst in OutMod.TextureSets)
        {
            var newFormKey = new FormKey(OutMod.ModKey, txst.FormKey.ID);
            InitialOutModTextureSets.Add(txst.Duplicate(newFormKey));
        }

        InitialAllocatedFormIDs = [.. allocatedFormIDs];
        InitialLastUsedFormID = lastUsedFormID;
    }
}
