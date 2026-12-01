using System;

class Program
{
    // System.Decimal is a 96-bit integer with a scale, and its arithmetic is where the next
    // refusal will be: .NET Framework implements + - * / and the conversions as internal calls.
    static void Main()
    {
        decimal a = 12.5m, b = 3m;
        Console.WriteLine(a + b);
        Console.WriteLine(a - b);
        Console.WriteLine(a * b);
        Console.WriteLine(a / b);
        Console.WriteLine(decimal.Round(a / b, 2));
        Console.WriteLine((a / b).ToString("F3"));
        Console.WriteLine(decimal.Parse("1234.56"));
        Console.WriteLine(decimal.MaxValue);
        Console.WriteLine(decimal.MinValue);
        Console.WriteLine(decimal.Zero == 0m);
        Console.WriteLine(a > b);
        Console.WriteLine((int)7.9m);
        Console.WriteLine(decimal.Negate(a));
        Console.WriteLine(decimal.Truncate(a / b));
        Console.WriteLine((1.0m / 3.0m).ToString());
        Console.WriteLine(decimal.GetBits(a)[3]);
        Console.WriteLine(decimal.Remainder(10m, 3m));
    }
}
