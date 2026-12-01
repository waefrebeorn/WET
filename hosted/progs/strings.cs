using System;
class Program {
    static void Main() {
        string s = "Hello, World";
        Console.WriteLine(s.ToUpper());
        Console.WriteLine(s.Substring(7).Length.ToString());
        Console.WriteLine(s.Replace("l", "L").Length.ToString());
        Console.WriteLine(s.Split(',').Length.ToString());
        Console.WriteLine(s.IndexOf("World").ToString());
        Console.WriteLine(string.Join("-", new string[] { "a", "b", "c" }));
        string t = "";
        for (int i = 0; i < 4; i++) t += i.ToString();
        Console.WriteLine(t + " " + t.Length.ToString());
    }
}
