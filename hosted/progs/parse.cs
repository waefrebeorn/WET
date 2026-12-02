using System;
using System.Globalization;

class Program
{
    static void Try(string tag, Func<int> f)
    {
        try { Console.WriteLine(tag + "=" + f()); }
        catch (Exception e) { Console.WriteLine(tag + "!" + e.GetType().Name); }
    }

    static void TryL(string tag, Func<long> f)
    {
        try { Console.WriteLine(tag + "=" + f()); }
        catch (Exception e) { Console.WriteLine(tag + "!" + e.GetType().Name); }
    }

    // Int32.Parse/Int64.Parse are the BCL's own IL down to ParseNumbers.StringToInt, and the
    // STYLE is what says whether the text is decimal or hexadecimal. This runtime has exactly one
    // culture -- the invariant one -- so the four culture-shaped flags (thousands, decimal point,
    // exponent, currency) are refused by name instead of answered with a guess.
    static void Main()
    {
        Try("plain", () => int.Parse("42"));
        Try("neg", () => int.Parse("-42"));
        Try("plus", () => int.Parse("+42"));
        Try("white", () => int.Parse("  42  "));
        Try("hex", () => int.Parse("1f", NumberStyles.HexNumber));
        Try("hexbig", () => int.Parse("ffffffff", NumberStyles.HexNumber));
        Try("hexmax", () => int.Parse("7fffffff", NumberStyles.HexNumber));
        Try("integer", () => int.Parse("-42", NumberStyles.Integer));
        Try("max", () => int.Parse("2147483647"));
        Try("overflow", () => int.Parse("2147483648"));
        Try("format", () => int.Parse("12x"));
        Try("empty", () => int.Parse(""));
        Try("paren", () => int.Parse("(7)", NumberStyles.AllowParentheses));
        Try("convt", () => Convert.ToInt32("77"));

        TryL("l_plain", () => long.Parse("-9000000000"));
        TryL("l_hex", () => long.Parse("ffffffffffffffff", NumberStyles.HexNumber));
        TryL("l_max", () => long.Parse("9223372036854775807"));

        // The style flags are not decoration: each one decides whether a character is a digit, a
        // separator or an error, and every rule below was measured against the CLR rather than
        // assumed. Group separators are NOT position-checked; a fractional digit must be zero or
        // the value is an overflow, not a format error; an exponent scales and can overflow.
        Try("st_trailSep", () => int.Parse("1234,", NumberStyles.Number));
        Try("st_badGroup", () => int.Parse("12,34", NumberStyles.Number));
        Try("st_leadSep", () => int.Parse(",123", NumberStyles.Number));
        Try("st_fracNonzero", () => int.Parse("12.5", NumberStyles.Number));
        Try("st_fracZero", () => int.Parse("12.00", NumberStyles.Number));
        Try("st_pointOnly", () => int.Parse(".5", NumberStyles.Number));
        Try("st_expEmpty", () => int.Parse("1e", NumberStyles.Float));
        Try("st_expPlus", () => int.Parse("1e+2", NumberStyles.Float));
        Try("st_expVal", () => int.Parse("12e2", NumberStyles.Float));
        Try("st_expOver", () => int.Parse("1e10", NumberStyles.Float));
        Try("st_expNeg", () => int.Parse("1e-3", NumberStyles.Float));
        Try("st_floatZeroFrac", () => int.Parse("12.00", NumberStyles.Float));
        Try("st_floatGroup", () => int.Parse("1,234.00", NumberStyles.Float));
        Try("st_numGroupFrac", () => int.Parse("1,234.00", NumberStyles.Number));
        Try("st_trailingJunk", () => int.Parse("12 x", NumberStyles.Number));
        Try("st_manyGroups", () => int.Parse("1,234,567", NumberStyles.Number));
        Try("st_parenCurrency", () => int.Parse("(1,234)", NumberStyles.Currency));
        Try("st_hexUnsigned", () => int.Parse("ffffffff", NumberStyles.HexNumber));

        Console.WriteLine(int.Parse("  -0017  ") + " " + int.Parse("+0"));
        Console.WriteLine(long.Parse("1", NumberStyles.AllowLeadingWhite | NumberStyles.AllowLeadingSign));

        // A framework enum is declared in mscorlib, so its literals and its [Flags] attribute live
        // in mscorlib's metadata: a boxed NumberStyles printed its TYPE NAME until the lookup
        // switched to the image that declares the enum.
        Console.WriteLine("style=" + NumberStyles.Number + "|" + NumberStyles.Any + "|" +
                          (NumberStyles.AllowLeadingWhite | NumberStyles.AllowTrailingWhite));
        Console.WriteLine("dow=" + DayOfWeek.Monday + " " + ((int)DayOfWeek.Sunday));
    }
}
