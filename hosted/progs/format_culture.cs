using System;

class Program
{
    // The three standard numeric formats that used to be refused: N inserts the culture's group
    // separator, P multiplies by 100 and appends '%', C prints the currency symbol. They are
    // answered now from the host's locale -- the same GetLocaleInfoEx calls the CLR reads -- so
    // the numbers below are the CLR's own, sign placement and all.
    static void Main()
    {
        Console.WriteLine(string.Format("{0:N1}", 1234.5));
        Console.WriteLine(string.Format("{0:P0}", 0.25));
        Console.WriteLine(string.Format("{0:C2}", 12.5));
        Console.WriteLine(string.Format("{0:N2}", -1234.5));
        Console.WriteLine(string.Format("{0:N2}", 1234567.0));
        Console.WriteLine(string.Format("{0:C2}", -12.5));
        Console.WriteLine(string.Format("{0:P2}", -0.257));
        Console.WriteLine(string.Format("{0:N3}", 0.0005));
        Console.WriteLine(string.Format("{0:N0}", 1234.5));
        Console.WriteLine(string.Format("{0:C0}", 12.5));
    }
}
