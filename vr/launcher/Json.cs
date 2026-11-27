using System;
using System.Collections;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Text;
using System.Web.Script.Serialization;

namespace GR2VR
{
    /// <summary>Small JSON helpers on what .NET Framework has built in (JavaScriptSerializer for reading).</summary>
    static class Json
    {
        public static Dictionary<string, object> ReadObject(string path)
        {
            try
            {
                if (!File.Exists(path)) return null;
                var text = File.ReadAllText(path, Encoding.UTF8);
                return new JavaScriptSerializer { MaxJsonLength = int.MaxValue }.DeserializeObject(text) as Dictionary<string, object>;
            }
            catch
            {
                return null;
            }
        }

        /// <summary>UTF-8 without a byte-order mark (the port's Python launcher cannot read one), indented.</summary>
        public static void WriteObject(string path, IDictionary<string, object> obj)
        {
            var sb = new StringBuilder();
            Write(sb, obj, 0);
            sb.Append('\n');
            File.WriteAllText(path, sb.ToString(), new UTF8Encoding(false));
        }

        static void Write(StringBuilder sb, object value, int indent)
        {
            switch (value)
            {
                case null:
                    sb.Append("null");
                    break;
                case string s:
                    sb.Append('"');
                    foreach (var c in s)
                    {
                        switch (c)
                        {
                            case '"': sb.Append("\\\""); break;
                            case '\\': sb.Append("\\\\"); break;
                            case '\n': sb.Append("\\n"); break;
                            case '\r': sb.Append("\\r"); break;
                            case '\t': sb.Append("\\t"); break;
                            default:
                                if (c < 0x20) sb.Append("\\u").Append(((int)c).ToString("x4"));
                                else sb.Append(c);
                                break;
                        }
                    }
                    sb.Append('"');
                    break;
                case bool b:
                    sb.Append(b ? "true" : "false");
                    break;
                case IDictionary<string, object> d:
                {
                    if (d.Count == 0) { sb.Append("{}"); break; }
                    sb.Append("{\n");
                    var first = true;
                    foreach (var kv in d)
                    {
                        if (!first) sb.Append(",\n");
                        first = false;
                        sb.Append(' ', indent + 2);
                        Write(sb, kv.Key, 0);
                        sb.Append(": ");
                        Write(sb, kv.Value, indent + 2);
                    }
                    sb.Append('\n').Append(' ', indent).Append('}');
                    break;
                }
                case IEnumerable list:
                {
                    sb.Append('[');
                    var first = true;
                    foreach (var item in list)
                    {
                        if (!first) sb.Append(", ");
                        first = false;
                        Write(sb, item, indent + 2);
                    }
                    sb.Append(']');
                    break;
                }
                case IFormattable f:
                    sb.Append(f.ToString(null, CultureInfo.InvariantCulture));
                    break;
                default:
                    Write(sb, value.ToString(), indent);
                    break;
            }
        }

        public static string Str(Dictionary<string, object> d, string key, string def)
        {
            if (d == null || !d.TryGetValue(key, out var v) || v == null) return def;
            return Convert.ToString(v, CultureInfo.InvariantCulture);
        }

        public static double Num(Dictionary<string, object> d, string key, double def)
        {
            if (d == null || !d.TryGetValue(key, out var v) || v == null) return def;
            try { return Convert.ToDouble(v, CultureInfo.InvariantCulture); } catch { return def; }
        }

        public static double? NumOrNull(Dictionary<string, object> d, string key)
        {
            if (d == null || !d.TryGetValue(key, out var v) || v == null) return null;
            try { return Convert.ToDouble(v, CultureInfo.InvariantCulture); } catch { return null; }
        }

        public static bool Bool(Dictionary<string, object> d, string key, bool def)
        {
            if (d == null || !d.TryGetValue(key, out var v) || v == null) return def;
            if (v is bool b) return b;
            return def;
        }
    }
}
