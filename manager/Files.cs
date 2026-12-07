using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Reflection;
using System.Security.Cryptography;
using System.Text;
using System.Text.RegularExpressions;
using Microsoft.Win32;

namespace Sdmod
{
    internal static class Files
    {
        internal const string GameExe = "sdhdship.exe";
        internal const string ManagerExe = "SdmodManager.exe";
        const string OwnerFile = "installer.sha256";
        static readonly StringComparer Names = StringComparer.OrdinalIgnoreCase;
        static readonly Regex IdPattern = new Regex(@"^[a-z0-9][a-z0-9_.-]{0,62}$");
        static readonly Regex Devices = new Regex(@"^(CON|PRN|AUX|NUL|COM[1-9]|LPT[1-9])(?:\.|$)", RegexOptions.IgnoreCase);

        internal static string GameFrom(string path)
        {
            if (string.IsNullOrWhiteSpace(path)) throw new InvalidDataException("Choose the folder containing sdhdship.exe.");
            path = Path.GetFullPath(path.Trim().Trim('"'));
            if (File.Exists(path) && Names.Equals(Path.GetFileName(path), GameExe)) path = Path.GetDirectoryName(path);
            if (!File.Exists(Path.Combine(path, GameExe))) throw new InvalidDataException("Choose the folder containing sdhdship.exe.");
            return path;
        }

        internal static string Build(string game)
        {
            using (var file = File.Open(Path.Combine(game, GameExe), FileMode.Open, FileAccess.Read, FileShare.ReadWrite))
            using (var reader = new BinaryReader(file))
            {
                if (file.Length < 512 || reader.ReadUInt16() != 0x5A4D) return "Unsupported build";
                file.Position = 0x3C;
                long pe = reader.ReadUInt32();
                if (pe < 64 || pe > file.Length - 264) return "Unsupported build";
                file.Position = pe;
                if (reader.ReadUInt32() != 0x4550 || reader.ReadUInt16() != 0x8664) return "Unsupported build";
                int sectionCount = reader.ReadUInt16();
                uint time = reader.ReadUInt32();
                file.Position = pe + 20;
                int optionalSize = reader.ReadUInt16();
                file.Position = pe + 24;
                if (optionalSize < 120 || reader.ReadUInt16() != 0x20B) return "Unsupported build";
                file.Position = pe + 24 + 112;
                uint export = reader.ReadUInt32();
                if (time == 0x543D6BB0 && export == 0x201D660) return "GOG CL492282";
                if (export != 0x201D590) return "Unsupported build";
                uint nameRva = export + 12;
                long sections = pe + 24 + optionalSize;
                if (sections + 40L * sectionCount > file.Length) return "Unsupported build";
                for (int i = 0; i < sectionCount; i++)
                {
                    file.Position = sections + 40L * i + 12;
                    uint va = reader.ReadUInt32();
                    uint size = reader.ReadUInt32();
                    uint offset = reader.ReadUInt32();
                    if (nameRva < va || (long)nameRva + 4 > (long)va + size) continue;
                    long at = (long)offset + nameRva - va;
                    if (at + 4 > file.Length) break;
                    file.Position = at;
                    if (reader.ReadUInt32() == 0x201E094) return "Steam v1.0";
                }
                return "Unsupported build";
            }
        }

        internal static IEnumerable<string> Detect()
        {
            var guesses = new List<string> {Directory.GetCurrentDirectory(), AppDomain.CurrentDomain.BaseDirectory,
                Path.GetFullPath(Path.Combine(AppDomain.CurrentDomain.BaseDirectory, ".."))};
            foreach (var view in new[] { RegistryView.Registry32, RegistryView.Registry64 })
            {
                using (var local = RegistryKey.OpenBaseKey(RegistryHive.LocalMachine, view))
                using (var gog = local.OpenSubKey(@"SOFTWARE\GOG.com\Games\1741843789"))
                {
                    if (gog != null) guesses.Add(gog.GetValue("path") as string);
                }
            }

            var steam = Registry.GetValue(@"HKEY_CURRENT_USER\Software\Valve\Steam", "SteamPath", null) as string;
            var libraries = new List<string> { steam, Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ProgramFilesX86), "Steam") };
            foreach (var root in libraries.Where(x => !string.IsNullOrEmpty(x)).ToArray())
            {
                var folders = Path.Combine(root, "steamapps", "libraryfolders.vdf");
                if (!File.Exists(folders)) continue;
                foreach (Match match in Regex.Matches(File.ReadAllText(folders), "\x22path\x22\\s+\x22([^\x22]+)\x22"))
                    libraries.Add(match.Groups[1].Value.Replace(@"\\", @"\"));
            }
            foreach (string library in libraries.Where(x => !string.IsNullOrEmpty(x)).Distinct(Names))
            {
                string apps = Path.Combine(library, "steamapps");
                string folder = "SleepingDogsDefinitiveEdition";
                string manifest = Path.Combine(apps, "appmanifest_307690.acf");
                if (File.Exists(manifest))
                {
                    var match = Regex.Match(File.ReadAllText(manifest), "\x22installdir\x22\\s+\x22([^\x22]+)\x22");
                    if (match.Success) folder = match.Groups[1].Value;
                }
                guesses.Add(Path.Combine(apps, "common", folder));
            }
            return guesses.Where(path => !string.IsNullOrEmpty(path) && File.Exists(Path.Combine(path, GameExe)))
                .Select(Path.GetFullPath).Distinct(Names);
        }

        internal static string Root(string game) { return Path.Combine(game, "sdmod"); }
        internal static void RequireClosed(string game)
        {
            string target = Path.Combine(game, GameExe);
            foreach (var process in Process.GetProcessesByName("sdhdship"))
            using (process)
            {
                try { if (!Names.Equals(process.MainModule.FileName, target)) continue; }
                catch (InvalidOperationException) { continue; }
                catch (System.ComponentModel.Win32Exception) { }
                throw new InvalidOperationException("Close Sleeping Dogs before changing this installation.");
            }
        }

        static string Hash(string path)
        {
            using (var sha = SHA256.Create())
            using (var file = File.OpenRead(path))
                return BitConverter.ToString(sha.ComputeHash(file)).Replace("-", "");
        }

        static void ValidateOwner(string game, bool upgrading)
        {
            string proxy = Path.Combine(game, "dinput8.dll");
            if (!File.Exists(proxy)) return;
            string owner = Path.Combine(Root(game), OwnerFile);
            if (File.Exists(owner) && Names.Equals(File.ReadAllText(owner).Trim(), Hash(proxy))) return;
            if (upgrading)
            {
                string legacy = Path.Combine(Root(game), "installed-by-sdmod.txt");
                if (!File.Exists(owner) && File.Exists(legacy) &&
                    File.ReadAllText(legacy).StartsWith("dinput8.dll and this folder were installed by sdmod", StringComparison.Ordinal))
                {
                    string copy = Path.Combine(Root(game), "dinput8.before-setup." + Guid.NewGuid().ToString("N") + ".bak");
                    File.Copy(proxy, copy);
                    return;
                }
            }
            throw new InvalidOperationException("Another dinput8.dll is in the game folder, or the installed loader has been edited. Back it up and move it out of the game folder before installing.");
        }

        static string Temp() { return Directory.CreateDirectory(Path.Combine(Path.GetTempPath(), "sdmod-" + Guid.NewGuid().ToString("N"))).FullName; }
        static void CleanTemp(string folder)
        {
            if (Path.GetDirectoryName(folder).TrimEnd(Path.DirectorySeparatorChar) == Path.GetTempPath().TrimEnd(Path.DirectorySeparatorChar) &&
                Path.GetFileName(folder).StartsWith("sdmod-", StringComparison.Ordinal))
            {
                try { Directory.Delete(folder, true); } catch (IOException) { }
            }
        }

        internal static string Beneath(string root, string name)
        {
            var parts = name.Replace('\\', '/').Split('/');
            if (parts.Any(p => p.Length == 0 || p == "." || p == ".." ||
                p.EndsWith(".") || p.EndsWith(" ") || Devices.IsMatch(p) ||
                p.IndexOfAny(Path.GetInvalidFileNameChars()) >= 0))
                throw new InvalidDataException("Invalid package path: " + name);
            string prefix = Path.GetFullPath(root).TrimEnd(Path.DirectorySeparatorChar) + Path.DirectorySeparatorChar;
            string path = Path.GetFullPath(Path.Combine(prefix, Path.Combine(parts)));
            if (!path.StartsWith(prefix, StringComparison.OrdinalIgnoreCase))
                throw new InvalidDataException("Path outside package: " + name);
            return path;
        }

        static void Extract(Stream zip, string folder)
        {
            using (var archive = new ZipArchive(zip, ZipArchiveMode.Read, true))
            {
                long bytes = 0;
                foreach (var entry in archive.Entries)
                {
                    if (entry.FullName.EndsWith("/") || entry.FullName.EndsWith("\\"))
                    {
                        Directory.CreateDirectory(Beneath(folder, entry.FullName.TrimEnd('/','\\')));
                        continue;
                    }
                    bytes += entry.Length;
                    if (bytes > 16L * 1024 * 1024 * 1024) throw new InvalidDataException("The ZIP expands beyond 16 GB.");
                    string dest = Beneath(folder, entry.FullName);
                    Directory.CreateDirectory(Path.GetDirectoryName(dest));
                    using (var input = entry.Open())
                    using (var output = new FileStream(dest, FileMode.CreateNew, FileAccess.Write))
                        input.CopyTo(output);
                }
            }
        }

        static IEnumerable<string> Tree(string dir)
        {
            if ((File.GetAttributes(dir) & FileAttributes.ReparsePoint) != 0) throw new InvalidDataException("Linked folders are not supported.");
            foreach (string file in Directory.GetFiles(dir))
            {
                if ((File.GetAttributes(file) & FileAttributes.ReparsePoint) != 0) throw new InvalidDataException("Linked files are not supported.");
                yield return file;
            }
            foreach (string child in Directory.GetDirectories(dir))
                foreach (string file in Tree(child)) yield return file;
        }

        internal static void Install(string game, Stream payload)
        {
            RequireClosed(game);
            if (Build(game) == "Unsupported build") throw new InvalidDataException("This executable does not match the GOG or Steam build supported by the loader.");
            string data = Root(game);
            if (Directory.Exists(data) && (File.GetAttributes(data) & FileAttributes.ReparsePoint) != 0)
                throw new IOException("The sdmod folder is a filesystem link.");
            ValidateOwner(game, true);
            string stage = Temp();
            var committed = new List<Tuple<string, string>>();
            try
            {
                Extract(payload, stage);
                string proxy = Path.Combine(stage, "dinput8.dll");
                if (!File.Exists(proxy) || !File.Exists(Path.Combine(stage, "sdmod", ManagerExe)))
                    throw new InvalidDataException("The installer payload is incomplete.");
                string stageData = Path.Combine(stage, "sdmod");
                File.WriteAllText(Path.Combine(stageData, OwnerFile), Hash(proxy));
                File.WriteAllText(Path.Combine(stageData, "installed-by-sdmod.txt"), "dinput8.dll and this folder were installed by sdmod");
                var files = Tree(stage).OrderBy(f => Names.Equals(f, proxy) ? 2 : Names.Equals(Path.GetFileName(f), OwnerFile) ? 1 : 0).ToArray();
                var dirs = new[] {"mods","mods-disabled","mods-removed","plugins"};
                foreach (string dir in dirs) Directory.CreateDirectory(Path.Combine(data, dir));
                foreach (string file in files)
                {
                    string target = Beneath(game, file.Substring(stage.Length + 1));
                    VerifyTreeParents(game, Path.GetDirectoryName(target));
                    Directory.CreateDirectory(Path.GetDirectoryName(target));
                    string previous = null;
                    if (File.Exists(target))
                    {
                        if ((File.GetAttributes(target) & FileAttributes.ReparsePoint) != 0)
                            throw new IOException("The installation contains a linked file: " + target);
                        previous = Path.Combine(stage, "old-" + committed.Count);
                        File.Copy(target, previous);
                    }
                    string next = target + "." + Guid.NewGuid().ToString("N") + ".tmp";
                    try
                    {
                        File.Copy(file, next);
                        if (previous != null) File.Replace(next, target, null);
                        else File.Move(next, target);
                        committed.Add(Tuple.Create(target, previous));
                    }
                    finally { if (File.Exists(next)) File.Delete(next); }
                }
            }
            catch
            {
                var rollbackFailures = new List<Exception>();
                foreach (var write in committed.AsEnumerable().Reverse())
                {
                    try { if (write.Item2 == null) File.Delete(write.Item1); else File.Copy(write.Item2, write.Item1, true); }
                    catch (IOException e) { rollbackFailures.Add(e); }
                    catch (UnauthorizedAccessException e) { rollbackFailures.Add(e); }
                }
                if (rollbackFailures.Count != 0)
                {
                    string saved = stage;
                    stage = null;
                    throw new IOException("Setup could not restore every file. Your previous files are in " + saved, new AggregateException(rollbackFailures));
                }
                throw;
            }
            finally { if (stage != null) CleanTemp(stage); }
        }

        static void VerifyTreeParents(string root, string folder)
        {
            for (var dir = new DirectoryInfo(folder); dir != null && !Names.Equals(root, dir.FullName); dir = dir.Parent)
                if (dir.Exists && (dir.Attributes & FileAttributes.ReparsePoint) != 0)
                    throw new IOException("Installation path contains a linked folder: " + dir.FullName);
        }

        internal static void Uninstall(string game)
        {
            RequireClosed(game);
            ValidateOwner(game, false);
            File.Delete(Path.Combine(game, "dinput8.dll"));
            File.Delete(Path.Combine(Root(game), OwnerFile));
            File.Delete(Path.Combine(Root(game), "installed-by-sdmod.txt"));
        }

        internal static void CheckId(string id)
        {
            if (!IdPattern.IsMatch(id ?? "") || Devices.IsMatch(id) || id.EndsWith("."))
                throw new InvalidDataException("Use a lowercase mod ID such as my_mod.");
        }

        internal static string CopyMod(string game, string from, bool zip)
        {
            RequireClosed(game);
            string staging = Temp();
            string mods = Path.Combine(Root(game), "mods");
            string incoming = null;
            try
            {
                if (zip)
                {
                    using (var input = File.OpenRead(from)) Extract(input, staging);
                    from = staging;
                    if (!File.Exists(Path.Combine(from, "mod.ini")))
                    {
                        string[] roots = Directory.GetDirectories(from).Where(d => File.Exists(Path.Combine(d, "mod.ini"))).ToArray();
                        if (roots.Length != 1 || Directory.GetDirectories(from).Length != 1)
                            throw new InvalidDataException("A mod ZIP must contain mod.ini at its root or inside one mod folder.");
                        from = roots[0];
                    }
                }
                var item = ModInfo.Read(from, true);
                item.ValidateFiles();
                VerifyTreeParents(game, mods);
                string disabled = Path.Combine(Root(game), "mods-disabled");
                if (Mods(game).Any(m => Names.Equals(m.Id, item.Id)))
                    throw new IOException("A mod with ID " + item.Id + " is already installed. Remove it before importing another copy.");
                bool enabled = item.Requires.All(id => Mods(game).Any(m => m.Enabled && Names.Equals(m.Id, id)));
                VerifyTreeParents(game, disabled);
                string destination = Beneath(enabled ? mods : disabled, item.Id);
                if (Directory.Exists(Beneath(mods, item.Id)) || Directory.Exists(Beneath(disabled, item.Id)))
                    throw new IOException("A folder for that mod already exists.");
                incoming = Path.Combine(Root(game), ".import-" + Guid.NewGuid().ToString("N"));
                Directory.CreateDirectory(incoming);
                foreach (string file in Tree(from))
                {
                    string dest = Beneath(incoming, file.Substring(from.TrimEnd('\\', '/').Length + 1));
                    Directory.CreateDirectory(Path.GetDirectoryName(dest));
                    File.Copy(file, dest);
                }
                Directory.CreateDirectory(Path.GetDirectoryName(destination));
                Directory.Move(incoming, destination);
                incoming = null;
                return item.Id;
            }
            finally
            {
                CleanTemp(staging);
                if (incoming != null && Directory.Exists(incoming) && Names.Equals(Path.GetDirectoryName(incoming), Root(game)) &&
                    Path.GetFileName(incoming).StartsWith(".import-", StringComparison.Ordinal)) Directory.Delete(incoming, true);
            }
        }

        internal static IEnumerable<ModInfo> Mods(string game)
        {
            foreach (bool enabled in new[] {true,false})
            {
                string dir = Path.Combine(Root(game), enabled ? "mods" : "mods-disabled");
                if (!Directory.Exists(dir)) continue;
                foreach (string child in Directory.GetDirectories(dir))
                {
                    if (!File.Exists(Path.Combine(child, "mod.ini"))) continue;
                    ModInfo item = ModInfo.Read(child, enabled);
                    yield return item;
                }
            }
        }

        internal static void MoveMod(string game, ModInfo mod, bool remove)
        {
            RequireClosed(game);
            string root = Root(game);
            var active = Mods(game).ToArray();
            if (remove || mod.Enabled)
            {
                var users = active.Where(m => m.Enabled && m.Requires.Contains(mod.Id, Names)).Select(m => m.Name).ToArray();
                if (users.Length != 0) throw new InvalidOperationException("Disable these dependent mods first: " + string.Join(", ", users));
            }
            else
            {
                var missing = mod.Requires.Where(id => !active.Any(m => m.Enabled && Names.Equals(m.Id, id))).ToArray();
                if (missing.Length != 0) throw new InvalidOperationException("Enable these required mods first: " + string.Join(", ", missing));
            }
            string section = remove ? "mods-removed" : mod.Enabled ? "mods-disabled" : "mods";
            string dest = Path.Combine(root, section);
            VerifyTreeParents(game, dest);
            VerifyTreeParents(game, mod.Folder);
            Directory.CreateDirectory(dest);
            string name = Path.GetFileName(mod.Folder);
            if (remove) name += "-" + DateTime.UtcNow.ToString("yyyyMMdd-HHmmssfff");
            Directory.Move(mod.Folder, Beneath(dest, name));
        }

        internal static void Starter(string folder, string id)
        {
            CheckId(id);
            if (Directory.Exists(folder) || File.Exists(folder)) throw new IOException("A project with that name already exists.");
            Directory.CreateDirectory(Path.Combine(folder, "src", "Data", "Mods", id));
            File.WriteAllText(Path.Combine(folder, "mod.ini"), "[mod]\r\nid=" + id +
                "\r\nname=" + id.Replace('_',' ') + "\r\ndescription=\r\narchive=\r\npropertysets=\r\n", Encoding.ASCII);
            File.WriteAllText(Path.Combine(folder, "README.txt"), "Add your game resources under src\\Data\\Mods\\" + id +
                ". Add exported PropertySet XML beside mod.ini. Use Build mod ZIP in the manager when the project is ready.\r\n");
        }

        static void RunPacker(string game, params string[] args)
        {
            string exe = Path.Combine(Root(game), "tools", "sdpack.exe");
            if (!File.Exists(exe)) throw new IOException("sdpack.exe is missing. Run Setup to repair the authoring tools.");
            var info = new ProcessStartInfo(exe, string.Join(" ", args.Concat(new[] { "--game", game })
                .Select(a => "\"" + a + (a.EndsWith("\\") ? "\\" : "") + "\"")));
            info.WorkingDirectory = game;
            info.UseShellExecute = false; info.CreateNoWindow = true;
            info.RedirectStandardOutput = true; info.RedirectStandardError = true;
            using (var process = Process.Start(info))
            {
                var error = process.StandardError.ReadToEndAsync();
                string output = process.StandardOutput.ReadToEnd();
                process.WaitForExit();
                if (process.ExitCode != 0) throw new InvalidDataException(output + error.Result);
            }
        }

        internal static void Package(string game, string source, string destination)
        {
            var item = ModInfo.Read(source, true);
            string stage = Temp();
            string data = Path.Combine(source, "src");
            string parent = Path.GetDirectoryName(Path.GetFullPath(destination));
            string next = Path.Combine(parent, ".sdmod-" + Guid.NewGuid().ToString("N") + ".zip");
            try
            {
                string builtArchive = null;
                if (Directory.Exists(data) && Tree(data).Any())
                {
                    if (item.Archives.Length > 1 || (item.Archives.Length == 1 &&
                        (!Names.Equals(Path.GetExtension(item.Archives[0]), ".bix") ||
                         item.Archives[0] != Path.GetFileName(item.Archives[0]))))
                        throw new InvalidDataException("A project with src can build a single archive. Use a short .bix filename.");
                    string stem = item.Archives.Length == 1 ? Path.GetFileNameWithoutExtension(item.Archives[0]) :
                        item.Id.Length <= 9 ? item.Id : "a";
                    CheckId(stem.ToLowerInvariant());
                    string archiveName = @"sdmod\mods\" + item.Id + "\\" + stem;
                    if (archiveName.Length > 31)
                        throw new InvalidDataException("The game limits archive paths to 31 characters. Use a shorter project ID or archive filename.");
                    RunPacker(game, "pack", data, "--name", archiveName, "--mod", item.Id, "--out", stage);
                    builtArchive = stem + ".bix";
                }
                foreach (var file in Directory.GetFiles(source))
                {
                    string name = Path.GetFileName(file);
                    if (Names.Equals(name, "mod.ini") || name.StartsWith("thumbnail.", StringComparison.OrdinalIgnoreCase) ||
                        new[] {".xml",".txt",".md",".bix",".big",".bnk",".sdanim",".sdgp",".sdui",".ttf",".bin",".hknav"}.Contains(Path.GetExtension(name), Names))
                    {
                        string dest = Beneath(stage, name);
                        if (!File.Exists(dest)) File.Copy(file, dest);
                    }
                }
                string ini = Path.Combine(stage, "mod.ini");
                if (builtArchive != null && item.Archives.Length == 0)
                {
                    string cfg = File.ReadAllText(ini);
                    cfg = new Regex(@"^\s*\[mod\][ \t]*\r?$", RegexOptions.Multiline | RegexOptions.IgnoreCase)
                        .Replace(cfg, "[mod]\r\narchive=" + builtArchive, 1);
                    cfg = Regex.Replace(cfg, @"^archive=[ \t]*\r?\n", "", RegexOptions.Multiline | RegexOptions.IgnoreCase);
                    File.WriteAllText(ini, cfg, Encoding.UTF8);
                }
                var packed = ModInfo.Read(stage, true);
                packed.ValidateFiles();
                foreach (var archive in packed.Archives) RunPacker(game, "verify", Beneath(stage, archive));
                ZipFile.CreateFromDirectory(stage, next, CompressionLevel.Optimal, false);
                if (File.Exists(destination)) File.Replace(next, destination, null);
                else File.Move(next, destination);
            }
            finally
            {
                if (File.Exists(next)) File.Delete(next);
                CleanTemp(stage);
            }
        }

        internal sealed class ModInfo
        {
            internal string Folder, Id, Name, Description;
            internal bool Enabled;
            internal string[] Archives, Properties, Requires;
            internal static ModInfo Read(string folder, bool enabled)
            {
                var values = new Dictionary<string, string>(Names);
                bool relevant = false;
                foreach (string raw in File.ReadLines(Path.Combine(folder, "mod.ini")))
                {
                    string line = raw.Trim();
                    if (line.StartsWith("[")) relevant = Names.Equals(line, "[mod]");
                    int eq = line.IndexOf('=');
                    if (relevant && eq > 0 && !line.StartsWith(";") && !line.StartsWith("#"))
                    {
                        string key = line.Substring(0, eq).Trim();
                        if (!values.ContainsKey(key)) values[key] = line.Substring(eq + 1).Trim().Trim('"');
                    }
                }
                Func<string, string> get = k => values.ContainsKey(k) ? values[k] : "";
                string id = get("id");
                if (id.Length == 0) id = Path.GetFileName(folder.TrimEnd('\\','/'));
                CheckId(id);
                Func<string, string[]> list = k => get(k).Split(',').Select(s => s.Trim()).Where(s => s.Length > 0).ToArray();
                return new ModInfo { Folder = folder, Id = id, Name = get("name").Length == 0 ? id : get("name"),
                    Description = get("description"), Enabled = enabled, Archives = list("archive"),
                    Properties = list("propertysets"), Requires = list("requires") };
            }

            internal void ValidateFiles()
            {
                foreach (string archive in Archives)
                {
                    if (!Names.Equals(Path.GetExtension(archive), ".bix") || !File.Exists(Beneath(Folder, archive)) ||
                        !File.Exists(Beneath(Folder, Path.ChangeExtension(archive, ".big"))))
                        throw new InvalidDataException("Missing archive pair for " + archive);
                }
                foreach (string set in Properties)
                    if (!Names.Equals(Path.GetExtension(set), ".xml") || !File.Exists(Beneath(Folder, set)))
                        throw new InvalidDataException("Missing PropertySet " + set);
                foreach (string id in Requires) CheckId(id);
            }

            internal string Thumbnail(string game)
            {
                foreach (var name in new[] {"thumbnail.jpg","thumbnail.png"})
                {
                    string local = Path.Combine(Folder,name);
                    if (File.Exists(local)) return local;
                }
                var catalog = Path.Combine(Root(game), "catalog", Id + ".jpg");
                return File.Exists(catalog) ? catalog : null;
            }
        }

        internal static string BundledGuide()
        {
            using (var payload = EmbeddedPayload())
            {
                if (payload == null) return null;
                using (var archive = new ZipArchive(payload, ZipArchiveMode.Read))
                {
                    var guide = archive.Entries.FirstOrDefault(e =>
                        Names.Equals(e.FullName.Replace('\\', '/'), "sdmod/docs/GETTING-STARTED.html"));
                    if (guide == null) return null;
                    string path = Path.Combine(Temp(), "GETTING-STARTED.html");
                    guide.ExtractToFile(path);
                    return path;
                }
            }
        }

        internal static Stream EmbeddedPayload()
        {
            return Assembly.GetExecutingAssembly().GetManifestResourceStream("setup.zip");
        }
    }
}
