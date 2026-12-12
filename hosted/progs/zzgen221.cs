using System;

public static class Program
{
    public static int Main()
    {
        Console.WriteLine("open tok=0x" + typeof(Nullable<>).MetadataToken.ToString("X8"));
        Console.WriteLine("closed tok=0x" + typeof(int?).MetadataToken.ToString("X8"));
        Console.WriteLine("ga tok=0x" + typeof(Nullable<>).GetGenericArguments()[0].MetadataToken.ToString("X8"));
        return 0;
    }
}
