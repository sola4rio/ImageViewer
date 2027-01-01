using System;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Text;
using System.Threading;
using System.Xml;

/// <summary>新しい版を、NAS の .appinstaller で確かめる。画面には触らない。</summary>
public static class AppUpdate
{
    private const string PackageName = "@@NAME@@";
    private const string Publisher = "CN=@@NAME@@";
    private const int MaxBytes = 64 << 10; // どちらのファイルも、ふつうは 1KB に満たない

    /// <summary>失敗の記録先。</summary>
    public static Action<Exception> LogFailure = delegate { };

    /// <summary>「1.2.3」か「1.2.3.0」。それ以外なら null。比べられるように、常に4つの数にする。</summary>
    public static Version ParseVersion(string text)
    {
        string[] parts = (text ?? "").Split('.');
        if (parts.Length < 3 || parts.Length > 4) return null;
        ushort[] numbers = new ushort[4];
        for (int i = 0; i < parts.Length; i++)
            if (!ushort.TryParse(parts[i], NumberStyles.None, CultureInfo.InvariantCulture, out numbers[i])) return null;
        return new Version(numbers[0], numbers[1], numbers[2], numbers[3]);
    }

    /// <summary>更新元の .appinstaller のパス。folder は実行ファイルのある場所(AppDomain.CurrentDomain.BaseDirectory)。
    /// パッケージに入れた update-source.txt から読む。インストールした版でなければ null。</summary>
    public static string FindSource(string folder)
    {
        string path = Path.Combine(folder, "update-source.txt");
        if (!File.Exists(path)) return null;
        string text = ReadSmallFile(path);
        return string.IsNullOrWhiteSpace(text) ? null : text.Trim();
    }

    /// <summary>.appinstaller が示す版。このアプリのものでないか、壊れていれば null。</summary>
    public static Version ParseInstaller(string xml)
    {
        try
        {
            XmlDocument document = new XmlDocument { XmlResolver = null };
            XmlReaderSettings settings = new XmlReaderSettings { DtdProcessing = DtdProcessing.Prohibit, XmlResolver = null };
            using (XmlReader reader = XmlReader.Create(new StringReader(xml), settings)) document.Load(reader); // 書いている途中なら失敗する
            XmlElement root = document.DocumentElement;
            if (root.LocalName != "AppInstaller") return null;
            XmlElement main = root.ChildNodes.OfType<XmlElement>().FirstOrDefault(e => e.LocalName == "MainPackage");
            if (main == null || main.GetAttribute("Name") != PackageName || main.GetAttribute("Publisher") != Publisher) return null;
            return ParseVersion(main.GetAttribute("Version"));
        }
        catch (XmlException)
        {
            return null;
        }
    }

    /// <summary>読めなければ null。応答しない NAS では長くかかるので、必ず UI スレッドの外で呼ぶ(Task.Run など)。</summary>
    public static Version ReadInstallerVersion(string installer)
    {
        string text = ReadSmallFile(installer);
        if (text == null) return null;
        Version version = ParseInstaller(text);
        if (version == null) LogFailure(new InvalidDataException(installer));
        return version;
    }

    /// <summary>Windows のアプリ インストーラーで開く。UI スレッドの外で呼ぶ。開けなければ false。</summary>
    public static bool OpenInstaller(string installer)
    {
        bool opened = false;
        Thread thread = new Thread(() => // シェルの拡張は、STA で呼ぶ必要がある
        {
            try
            {
                using (Process.Start(new ProcessStartInfo(installer) { UseShellExecute = true, ErrorDialog = false })) { }
                opened = true;
            }
            catch (Exception e)
            {
                LogFailure(e);
            }
        });
        thread.SetApartmentState(ApartmentState.STA);
        thread.Start();
        thread.Join();
        return opened;
    }

    private static string ReadSmallFile(string path)
    {
        try
        {
            using (FileStream file = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete))
            {
                byte[] bytes = new byte[MaxBytes + 1];
                int length = 0, read;
                while (length < bytes.Length && (read = file.Read(bytes, length, bytes.Length - length)) > 0) length += read;
                if (length > MaxBytes) throw new InvalidDataException("Too large: " + path);
                return new UTF8Encoding(false).GetString(bytes, 0, length).TrimStart('\uFEFF');
            }
        }
        catch (Exception e)
        {
            LogFailure(e);
            return null;
        }
    }
}
