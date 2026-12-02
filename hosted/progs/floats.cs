using System;
using System.Globalization;

// Floating point: the parse, the spelling, and the width of the answer. Every expectation here
// comes from the CLR at run time -- the fixture asserts nothing it was told.
class Program
{
    static void T(string tag, Func<double> f)
    {
        string r;
        try { r = f().ToString("R"); }
        catch (Exception e) { r = "!" + e.GetType().Name; }
        Console.WriteLine(tag + "=" + r);
    }

    static void TF(string tag, Func<float> f)
    {
        string r;
        try { r = f().ToString("R"); }
        catch (Exception e) { r = "!" + e.GetType().Name; }
        Console.WriteLine(tag + "=" + r);
    }

    static void Main()
    {
        // The grammar. .NET's float parse takes digits, one point and an exponent; it does NOT
        // take the C spellings "inf" or "infinity", and a literal too large for the type is an
        // overflow rather than an infinity.
        T("plain", () => double.Parse("1.5"));
        T("neg", () => double.Parse("-2.25"));
        T("small", () => double.Parse("1e-3"));
        T("big", () => double.Parse("1e308"));
        T("over", () => double.Parse("1e309"));
        T("nansym", () => double.Parse("NaN"));
        T("infsym", () => double.Parse("Infinity"));
        T("white", () => double.Parse("  2.5  "));
        T("int", () => double.Parse("42"));
        T("point", () => double.Parse(".5"));
        T("trailpoint", () => double.Parse("5."));
        T("pi", () => double.Parse("3.14159265358979"));
        T("max", () => double.Parse("1.7976931348623157E+308"));
        T("expcap", () => double.Parse("1E5"));
        T("expplus", () => double.Parse("2.5e+2"));
        T("expminus", () => double.Parse("2.5e-2"));
        T("zeros", () => double.Parse("0.000000"));
        T("junk", () => double.Parse("1.5x"));
        T("empty", () => double.Parse(""));

        // "R" is two candidates, not a search: the type's G format and, only if that does not
        // read back, the full 17 (or 9) digits. 1.0/3.0 is the case that shows it -- a 16-digit
        // spelling round-trips here but the CLR still prints 17, because it never tries 16.
        T("third", () => 1.0 / 3.0);
        T("twothirds", () => 2.0 / 3.0);
        T("tenth", () => 0.1);
        T("roundtrip", () => double.Parse("0.1") + 0.2);
        T("tiny", () => 1e-5);
        T("huge", () => 1e20);
        T("long17", () => 123456789012345678.0);
        T("negzero", () => -0.0);

        // A Single's answers are narrower and its text shorter: G7, or G9 when 7 will not do.
        TF("f_plain", () => float.Parse("1.5"));
        TF("f_pi", () => float.Parse("3.14159265"));
        TF("f_over", () => float.Parse("1e39"));
        TF("f_nan", () => float.Parse("NaN"));
        TF("f_third", () => 1f / 3f);
        TF("f_max", () => float.MaxValue);
        TF("f_eps", () => float.Epsilon);

        Console.WriteLine("f_default=" + (3.14159265f).ToString() + " d_default=" + (1.0 / 3.0).ToString());

        // A double[] initialised from a constant table is an RVA blob read by InitializeArray: the
        // eight bytes are the double's own, not the integer half of a slot.
        double[] rva = { 0.1, 0.25, 1.0 / 3.0 };
        Console.WriteLine("rva=" + rva[0].ToString("R") + "," + rva[1].ToString("R") + "," + rva[2].ToString("R"));

        // Bit-level questions about a double go through a managed pointer to the value
        // (`ldarga; conv.u; ldind.i8`), which has to see the double's bits.
        double nan = double.Parse("NaN");
        Console.WriteLine("nan=" + double.IsNaN(nan) + " self=" + (nan != nan) + " inf=" + double.IsInfinity(1.0 / 0.0));
        Console.WriteLine("bits=" + BitConverter.DoubleToInt64Bits(1.5));

        // Negative zero keeps its sign for arithmetic and loses it in text.
        double nz = -0.0;
        Console.WriteLine("nz_sign=" + (1.0 / nz < 0) + " nz_text=" + nz.ToString("R"));

        // And the console is the console's codepage, not UTF-8: these characters have to leave
        // here as the same bytes the CLR writes.
        Console.WriteLine("chars=é ö ß ∞ → 你好 €");
    }
}
