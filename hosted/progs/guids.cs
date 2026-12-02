using System;

// A Guid is sixteen bytes read as int, short, short, then eight loose bytes -- and the grouping is
// not the byte order. The four text forms, the little-endian byte array, and the four parse shapes
// are each measured here rather than assumed.
class Program
{
    static void S(string tag, Func<object> f)
    {
        string r;
        try
        {
            object o = f();
            r = o == null ? "<null>" : o.ToString();
        }
        catch (Exception e) { r = "!" + e.GetType().Name; }
        Console.WriteLine(tag + "=[" + r + "]");
    }

    static void Main()
    {
        Guid g = new Guid("0f8fad5b-d9cb-469f-a165-70867728950e");

        // The empty Guid is all zeros, and its ToString is the same sixteen zeros.
        S("empty", () => Guid.Empty);
        S("emptyeq", () => Guid.Empty == new Guid());
        S("default", () => default(Guid));

        // Every text form: D is the default, N drops the dashes, B and P bracket it, X is the field
        // list with 0x prefixes -- and an unknown specifier is a FormatException, not a fallback.
        S("d", () => g.ToString());
        S("n", () => g.ToString("N"));
        S("b", () => g.ToString("B"));
        S("p", () => g.ToString("P"));
        S("x", () => g.ToString("X"));
        S("bad_fmt", () => g.ToString("Z"));

        // ToByteArray is little-endian in the three leading fields and stored order after that, so
        // the round trip through a byte[] has to reproduce the same value.
        S("bytes", () =>
        {
            byte[] b = g.ToByteArray();
            return b[0] + "," + b[3] + "," + b[4] + "," + b[15];
        });
        S("newbytes", () => new Guid(new byte[]
        {
            0x5b, 0xad, 0x8f, 0x0f, 0xcb, 0xd9, 0x9f, 0x46,
            0xa1, 0x65, 0x70, 0x86, 0x77, 0x28, 0x95, 0x0e
        }).ToString());
        S("ctor4", () => new Guid(0x0f8fad5b, 0xd9cb, 0x469f,
                                  (byte)0xa1, (byte)0x65, (byte)0x70, (byte)0x86,
                                  (byte)0x77, (byte)0x28, (byte)0x95, (byte)0x0e).ToString());

        // Equality and ordering read all sixteen bytes; the hash is culture-free by definition.
        S("eq", () => g == new Guid("0f8fad5b-d9cb-469f-a165-70867728950e"));
        S("neq", () => g != Guid.Empty);
        S("cmp", () => g.CompareTo(Guid.Empty));
        S("hash", () => g.GetHashCode() == Guid.Empty.GetHashCode());

        // Parsing takes D, N, B and P; a hex run that is not 32 digits is a FormatException, and a
        // failed TryParse leaves the empty Guid rather than a null.
        S("parse", () => Guid.Parse("0F8FAD5B-D9CB-469F-A165-70867728950E").ToString());
        S("parse_n", () => Guid.Parse("0f8fad5bd9cb469fa16570867728950e").ToString());
        S("parse_b", () => Guid.Parse("{0f8fad5b-d9cb-469f-a165-70867728950e}").ToString());
        S("parse_p", () => Guid.Parse("(0f8fad5b-d9cb-469f-a165-70867728950e)").ToString());
        S("parse_short", () => Guid.Parse("0f8fad5b-d9cb-469f-a165-7086772895").ToString());
        S("parse_bad", () => Guid.Parse("nope").ToString());
        S("tryp", () =>
        {
            Guid o;
            bool ok = Guid.TryParse("nope", out o);
            return ok + "|" + o;
        });
        S("tryp_ok", () =>
        {
            Guid o;
            bool ok = Guid.TryParse("0f8fad5b-d9cb-469f-a165-70867728950e", out o);
            return ok + "|" + o;
        });

        // TryParseExact pins the SHAPE, and its out parameter is the last argument: a format that
        // does not match the text is a failure, not a parse.
        S("trype_n", () =>
        {
            Guid o;
            bool ok = Guid.TryParseExact("0f8fad5bd9cb469fa16570867728950e", "N", out o);
            return ok + "|" + o;
        });
        S("trype_d_on_n", () =>
        {
            Guid o;
            bool ok = Guid.TryParseExact("0f8fad5bd9cb469fa16570867728950e", "D", out o);
            return ok + "|" + o;
        });

        // Into a field, a local and an array element: the out cell is a managed pointer, and all
        // three storage shapes have to take the value.
        Holder h = new Holder();
        Guid loc;
        Guid[] arr = new Guid[1];
        bool f1 = Guid.TryParse("0f8fad5b-d9cb-469f-a165-70867728950e", out h.g);
        bool f2 = Guid.TryParse("0f8fad5b-d9cb-469f-a165-70867728950e", out loc);
        bool f3 = Guid.TryParse("0f8fad5b-d9cb-469f-a165-70867728950e", out arr[0]);
        Console.WriteLine("out=[" + f1 + "|" + h.g + "|" + f2 + "|" + loc + "|" + f3 + "|" + arr[0] + "]");

        // A fresh Guid is random, so only its shape is sizeable.
        S("new", () => Guid.NewGuid().ToString().Length);
        // Composition: the value goes through String.Format's own path, not through ToString.
        S("fmt", () => string.Format("<{0}>", g));
        S("concat", () => "id=" + g);
    }
}

class Holder
{
    public Guid g;
}
