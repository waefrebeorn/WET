using System;
using System.Text;
class Program {
    static void Main() {
        var sb = new StringBuilder();
        for (int i = 0; i < 4; i++) { sb.Append("x"); sb.Append(i.ToString()); }
        sb.Append('!');
        Console.WriteLine(sb.ToString());
        Console.WriteLine("len=" + sb.Length.ToString());
        sb.Insert(0, ">");
        sb.Replace("x1", "ONE");
        Console.WriteLine(sb.ToString());
        sb.Remove(0, 1);
        Console.WriteLine(sb.ToString());
        Console.WriteLine("cap=" + (sb.Capacity >= sb.Length).ToString());
    }
}
