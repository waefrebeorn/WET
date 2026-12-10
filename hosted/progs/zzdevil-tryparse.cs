using System;
class P {
    static void Show<T>(string name, bool ok, T v) { Console.WriteLine(name + ":" + ok + ":" + v); }
    static void Main() {
        byte b = 9; sbyte sb = 9; short s = 9; ushort us = 9;
        int i = 9; uint ui = 9; long l = 9; ulong ul = 9;
        Show("byte", byte.TryParse("255", out b), b);
        Show("byte-x", byte.TryParse("256", out b), b);
        Show("sbyte", sbyte.TryParse("-128", out sb), sb);
        Show("short", short.TryParse("  -12 ", out s), s);
        Show("ushort-x", ushort.TryParse("-1", out us), us);
        Show("int", int.TryParse("+42", out i), i);
        Show("int-x", int.TryParse("12x", out i), i);
        Show("int-null", int.TryParse(null, out i), i);
        Show("uint", uint.TryParse("4294967295", out ui), ui);
        Show("long-min", long.TryParse("-9223372036854775808", out l), l);
        Show("long-ovf", long.TryParse("9223372036854775808", out l), l);
        Show("ulong-max", ulong.TryParse("18446744073709551615", out ul), ul);
        Show("ulong-ovf", ulong.TryParse("18446744073709551616", out ul), ul);
        Show("int-styles", int.TryParse("8", System.Globalization.NumberStyles.Integer, null, out i), i);
    }
}
