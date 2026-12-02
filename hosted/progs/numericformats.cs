using System;

// Numeric format specifiers: what the digits ARE before they are rounded, which digits a width
// keeps, where the point and the separators go, and what "R" is allowed to print. Every expected
// value comes from the CLR on this machine.
class Program
{
    static void TD(string tag, double d, string f)
    {
        string r;
        try { r = d.ToString(f); }
        catch (Exception e) { r = "!" + e.GetType().Name; }
        Console.WriteLine(tag + "=[" + r + "]");
    }

    static void TM(string tag, decimal d, string f)
    {
        string r;
        try { r = d.ToString(f); }
        catch (Exception e) { r = "!" + e.GetType().Name; }
        Console.WriteLine(tag + "=[" + r + "]");
    }

    static void Main()
    {
        // F rounds the FIFTEEN-DIGIT spelling, not the binary value, and rounds half away from
        // zero: 1.005 is really 1.00499999999999989 as a double, and the CLR still says 1.01.
        TD("f0_05", 0.5, "F0");
        TD("f0_15", 1.5, "F0");
        TD("f0_25", 2.5, "F0");
        TD("f0_n15", -1.5, "F0");
        TD("f0_n25", -2.5, "F0");
        TD("f2_1005", 1.005, "F2");
        TD("f2_2675", 2.675, "F2");
        TD("f2_0125", 0.125, "F2");
        TD("f3_1e7", 1e-7, "F3");
        TD("f2_pi", 3.14159265358979, "F2");
        TD("f0_big", 1e20, "F0");
        TD("f20_third", 1.0 / 3.0, "F20");
        TD("f5_1", 1.0, "F5");
        TD("f_mid", 123456789.987654321, "F3");
        TD("f0_nzero", -0.0, "F2");
        TD("f0_n04", -0.4, "F0");

        // E writes a THREE-digit signed exponent, and the letter takes the specifier's case.
        TD("e3_1e7", 1e-7, "E3");
        TD("e2_big", 1234567.0, "E2");
        TD("e0_1", 1.0, "E0");
        TD("e3_neg", -0.000123456, "E3");
        TD("e5", 1234.5678, "E5");
        TD("e_lower", 1234.0, "e1");
        TD("e_big", 1.7976931348623157e308, "E3");

        // G builds its digits at the FULL width and then rounds once: G16 of 1/7 is the 17-digit
        // "0.14285714285714285" rounded at the sixteenth place, not a 16-digit conversion.
        TD("g4", 1234.5678, "G4");
        TD("g2", 0.000123456, "G2");
        TD("g7", 1234.5678, "G7");
        TD("g0", 1234.5678, "G0");
        TD("g15", 1.0 / 7.0, "G15");
        TD("g16", 1.0 / 7.0, "G16");
        TD("g17", 1.0 / 7.0, "G17");
        TD("g_small", 1e-300, "G5");

        // N groups, P scales the DIGITS by two places (so double.MaxValue still prints every
        // digit instead of overflowing into an infinity), and neither rounds a different way.
        TD("n2", 1234.5678, "N2");
        TD("n0", 1234567.0, "N0");
        TD("n3_neg", -1234567.891, "N3");
        TD("n2_small", 0.005, "N2");
        TD("p1", 0.12345, "P1");
        TD("p0", 0.5, "P0");
        TD("p2_neg", -0.1234, "P2");
        TD("p3", 0.123456, "P3");

        // X is a bit pattern at the value's own width and never signed.
        Console.WriteLine("x_i8=" + (-1L).ToString("X") + " x_i4=" + (-1).ToString("X") +
                          " x_prec=" + 255.ToString("X4") + " d_prec=" + (-42L).ToString("D6"));

        // Decimal rounds half away from zero too, and its precision is EVERY digit of the
        // specifier ("F10" read as "F1" printed "0.3" for a third).
        TM("m_half", 0.5m, "F0");
        TM("m_15", 1.5m, "F0");
        TM("m_25", 2.5m, "F0");
        TM("m_0125", 0.125m, "F2");
        TM("m_1005", 1.005m, "F2");
        TM("m_neg", -0.125m, "F2");
        TM("m_pad", 1m, "F3");
        TM("m_group", 1234567.891m, "N3");
        TM("m_pct", 0.257m, "P1");
        TM("m_third", 1m / 3m, "F10");
        TM("m_max", 79228162514264337593543950335m, "F0");
        TM("m_tiny", 0.0001m, "F2");
    }
}
