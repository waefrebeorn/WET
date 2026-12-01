using System;
using System.Globalization;

class Program
{
    // The conversions and the edges: decimal <-> double/float/int/long, TryParse, NumberStyles,
    // the exactness of 0.1 + 0.2, and a checked overflow that has to raise OverflowException.
    static void Main()
    {
        decimal a = 0.1m, b = 0.2m;
        Console.WriteLine(a + b == 0.3m);
        Console.WriteLine(a + b);
        Console.WriteLine((double)12.5m);
        Console.WriteLine((float)0.1m);
        Console.WriteLine((long)(decimal.MaxValue / 1000000000000000000m));
        Console.WriteLine((int)decimal.Negate(3.99m));
        decimal parsed;
        Console.WriteLine(decimal.TryParse("  42.5 ", out parsed));
        Console.WriteLine(parsed);
        Console.WriteLine(decimal.TryParse("4x2", out parsed));
        Console.WriteLine(decimal.Parse("1,234.5", NumberStyles.AllowThousands | NumberStyles.AllowDecimalPoint, CultureInfo.InvariantCulture));
        try
        {
            Console.WriteLine(decimal.Parse("1.5e3"));
        }
        catch (FormatException)
        {
            Console.WriteLine("bad");
        }
        Console.WriteLine(decimal.Parse("1.5e3", NumberStyles.Float));
        try
        {
            decimal big = decimal.MaxValue;
            Console.WriteLine(big + 1m);
        }
        catch (OverflowException)
        {
            Console.WriteLine("overflow");
        }
        try
        {
            Console.WriteLine(decimal.Divide(1m, 0m));
        }
        catch (DivideByZeroException)
        {
            Console.WriteLine("divzero");
        }
        Console.WriteLine(decimal.ToDouble(0.1m).ToString("R"));
        Console.WriteLine(7.9m % 2m);
        Console.WriteLine(decimal.Compare(1.10m, 1.1m));
        Console.WriteLine(1.10m.ToString("N2"));
        Console.WriteLine(1234567.891m.ToString("C"));
    }
}
