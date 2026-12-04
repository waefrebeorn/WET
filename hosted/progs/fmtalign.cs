using System;
class T {
    static void Main() {
        Console.Write("Running test {0, -25}", "GetIndexError_Null");
        Console.WriteLine("OK");
        Console.WriteLine("[{0,-10}]", "ab");
        Console.WriteLine("[{0,10}]", "ab");
        Console.WriteLine("[{0, -25}]", "ab");
        Console.WriteLine("[{0}]", "ab");
        Console.WriteLine(String.Format("{0,-8}|{1,8}", "x", "y"));
    }
}