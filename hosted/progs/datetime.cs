using System;

class Program
{
    // DateTime and TimeSpan are entirely managed in .NET Framework -- the tick arithmetic is IL --
    // so what refuses here is not the arithmetic but whatever reaches for the host's clock or the
    // culture. Every value below is fixed: no Now, no UtcNow.
    static void Main()
    {
        DateTime d = new DateTime(2020, 2, 29, 13, 45, 0);
        Console.WriteLine(d.ToString("yyyy-MM-dd HH:mm"));
        Console.WriteLine(d.DayOfWeek);
        Console.WriteLine(d.AddDays(1).ToString("yyyy-MM-dd"));
        Console.WriteLine(d.AddMonths(1).ToString("yyyy-MM-dd"));
        Console.WriteLine(d.AddYears(1).ToString("yyyy-MM-dd"));
        Console.WriteLine(d.Ticks);
        Console.WriteLine(new DateTime(d.Ticks).ToString("s"));
        Console.WriteLine(DateTime.IsLeapYear(d.Year));
        Console.WriteLine(DateTime.DaysInMonth(2020, 2));
        Console.WriteLine((d - new DateTime(2020, 1, 1)).TotalDays);
        Console.WriteLine(d.AddHours(-14).Hour);
        Console.WriteLine(d.Year + d.Month * 100 + d.Day);
        TimeSpan t = TimeSpan.FromMinutes(90);
        Console.WriteLine(t);
        Console.WriteLine(t.TotalHours);
        Console.WriteLine(t.Hours);
        Console.WriteLine(t.Minutes);
        Console.WriteLine(t.Ticks);
        Console.WriteLine(t + TimeSpan.FromMinutes(15));
        Console.WriteLine(TimeSpan.FromSeconds(2.5).TotalMilliseconds);
        Console.WriteLine(TimeSpan.FromTicks(t.Ticks * 2));
        Console.WriteLine(TimeSpan.Parse("01:30:00").Equals(t));
        Console.WriteLine(t.Negate());
        Console.WriteLine(d.TimeOfDay.TotalSeconds);
        Console.WriteLine(d.Date.ToString("yyyy-MM-dd"));
    }
}
