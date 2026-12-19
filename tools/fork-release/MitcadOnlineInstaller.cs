using System;
using System.Diagnostics;
using System.IO;
using System.Net;
using System.Security.Cryptography;
using System.Text;
using System.Threading;

internal static class MitcadOnlineInstaller
{
    private const string BaseUrl = "https://github.com/wodeya163/MitcadToME/releases/download/v1.0.0/";
    private const string FullHash = "0929352bd98c8767e8aadfe1c4a9f4c8b4cafc2b6b74741320674fa6f6b370f6";
    private const long FullSize = 236594338;

    private sealed class Part
    {
        public string Name;
        public long Size;
        public string Sha256;

        public Part(string name, long size, string sha256)
        {
            Name = name;
            Size = size;
            Sha256 = sha256;
        }
    }

    private static readonly Part[] Parts =
    {
        new Part("mitcad-1.0.0-windows-x64.exe.part00", 31457280, "eb458b25e41eda4f5cb0ee30e7b6234847d9cb0cc1d6d06c6c72e6be61cf9637"),
        new Part("mitcad-1.0.0-windows-x64.exe.part01", 31457280, "b81417e463fad9307f98a4d5d88ebe15555972a597730673b007b1cbdac0243e"),
        new Part("mitcad-1.0.0-windows-x64.exe.part02", 31457280, "970e68ec48c03154f463febc4674df0a6ae65862a5f1d7b23869ccc2bc12ec29"),
        new Part("mitcad-1.0.0-windows-x64.exe.part03", 31457280, "2822a0c0071ab1910a2ad55604a4a3f43f9aafc877024d020a78c00516524cf3"),
        new Part("mitcad-1.0.0-windows-x64.exe.part04", 31457280, "f5fe275322c8ce2ed84d7ff4bf07eb0bef8f30d7645e242f1c79ecf4425e7650"),
        new Part("mitcad-1.0.0-windows-x64.exe.part05", 31457280, "012516e7a8f026ad75b1e86aa3a6b63d6ee26e327de8d8d9cd472a668d0ce47a"),
        new Part("mitcad-1.0.0-windows-x64.exe.part06", 31457280, "4c5f35f6665bdfdd5727e63142eef188d09b557f0a92ea8b8f56942ece85cb1a"),
        new Part("mitcad-1.0.0-windows-x64.exe.part07", 16393378, "4363f6e2d5031bf1351a1b1512880aa40bba9f9f25f89c37f05ee160f758a5be")
    };

    public static int Main(string[] args)
    {
        try
        {
            ServicePointManager.SecurityProtocol = (SecurityProtocolType)3072;
            string work = Path.Combine(Path.GetTempPath(), "MitcadToME-1.0.0-download");
            Directory.CreateDirectory(work);
            string installer = Path.Combine(work, "mitcad-1.0.0-windows-x64.exe");
            Console.WriteLine("MitCad 1.0.0 online installer");
            Console.WriteLine("Downloading verified parts to " + work);
            for (int round = 1; round <= 2; round++)
            {
                bool ready = true;
                foreach (Part part in Parts)
                {
                    string path = Path.Combine(work, part.Name);
                    if (!DownloadPart(part, path, round))
                    {
                        ready = false;
                        break;
                    }
                }
                if (!ready)
                {
                    continue;
                }
                Console.WriteLine("Assembling installer...");
                using (FileStream output = new FileStream(installer, FileMode.Create, FileAccess.Write, FileShare.None))
                {
                    foreach (Part part in Parts)
                    {
                        using (FileStream input = File.OpenRead(Path.Combine(work, part.Name)))
                        {
                            input.CopyTo(output);
                        }
                    }
                }
                if (new FileInfo(installer).Length == FullSize && Sha256(installer) == FullHash)
                {
                    Console.WriteLine("Checksum verified. Starting MitCad installer...");
                    ProcessStartInfo start = new ProcessStartInfo(installer, JoinArguments(args));
                    start.UseShellExecute = true;
                    using (Process install = Process.Start(start))
                    {
                        if (install == null)
                        {
                            Console.Error.WriteLine("Could not start the MitCad installer.");
                            return 1;
                        }
                        Console.WriteLine("Waiting for the MitCad installer to finish...");
                        install.WaitForExit();
                        Console.WriteLine("MitCad installer finished with exit code " + install.ExitCode + ".");
                        return install.ExitCode;
                    }
                }
                Console.Error.WriteLine("Assembled installer failed verification; retrying.");
                File.Delete(installer);
            }
            Console.Error.WriteLine("Download failed after retries.");
            return 1;
        }
        catch (Exception error)
        {
            Console.Error.WriteLine("MitCad installer failed: " + error.Message);
            return 1;
        }
    }

    private static bool DownloadPart(Part part, string path, int round)
    {
        for (int attempt = 1; attempt <= 6; attempt++)
        {
            try
            {
                long existing = File.Exists(path) ? new FileInfo(path).Length : 0;
                if (existing > part.Size)
                {
                    File.Delete(path);
                    existing = 0;
                }
                if (existing == 0 && round > 1 && File.Exists(path))
                {
                    File.Delete(path);
                }
                if (existing < part.Size)
                {
                    HttpWebRequest request = (HttpWebRequest)WebRequest.Create(BaseUrl + Uri.EscapeDataString(part.Name));
                    request.UserAgent = "MitcadToME-1.0.0-bootstrap";
                    request.Timeout = 30000;
                    request.ReadWriteTimeout = 300000;
                    request.AllowAutoRedirect = true;
                    if (existing > 0)
                    {
                        request.AddRange(existing);
                    }
                    using (WebResponse response = request.GetResponse())
                    using (Stream input = response.GetResponseStream())
                    using (FileStream output = new FileStream(path, existing > 0 ? FileMode.Append : FileMode.Create, FileAccess.Write, FileShare.None))
                    {
                        byte[] buffer = new byte[1024 * 1024];
                        int read;
                        while ((read = input.Read(buffer, 0, buffer.Length)) > 0)
                        {
                            output.Write(buffer, 0, read);
                        }
                    }
                }
                if (new FileInfo(path).Length == part.Size && Sha256(path) == part.Sha256)
                {
                    Console.WriteLine("verified " + part.Name);
                    return true;
                }
                Console.Error.WriteLine("part verification failed: " + part.Name);
                File.Delete(path);
            }
            catch (Exception error)
            {
                Console.Error.WriteLine("part " + part.Name + " attempt " + attempt + ": " + error.Message);
                Thread.Sleep(2000);
            }
        }
        return false;
    }

    private static string Sha256(string path)
    {
        using (SHA256 hash = SHA256.Create())
        using (FileStream input = File.OpenRead(path))
        {
            byte[] digest = hash.ComputeHash(input);
            StringBuilder text = new StringBuilder(digest.Length * 2);
            foreach (byte value in digest)
            {
                text.Append(value.ToString("x2"));
            }
            return text.ToString();
        }
    }

    private static string JoinArguments(string[] args)
    {
        StringBuilder line = new StringBuilder();
        foreach (string arg in args)
        {
            if (line.Length > 0)
            {
                line.Append(' ');
            }
            // NSIS requires /D=path raw and last, even when path has spaces.
            if (arg.StartsWith("/D=", StringComparison.OrdinalIgnoreCase) ||
                (arg.Length > 0 && arg.IndexOfAny(new[] { ' ', '\t', '"' }) < 0))
            {
                line.Append(arg);
            }
            else
            {
                line.Append('"').Append(arg.Replace("\"", "\\\"")).Append('"');
            }
        }
        return line.ToString();
    }
}
