using System;
using System.Text;

class Program
{
    // Encoding is modelled by its state (a codepage), so the three encodings a program can
    // name without a provider answer through this runtime's own codec. Bytes are printed as
    // numbers, never as a decoded non-ASCII string: the console's codepage is the host's
    // opinion and would make the two sides differ for a reason that is not the interpreter's.
    static void Main()
    {
        byte[] u = Encoding.UTF8.GetBytes("héllo ☃");
        Console.WriteLine(u.Length);
        Console.WriteLine(BitConverter.ToString(u));
        Console.WriteLine(Encoding.UTF8.GetByteCount("héllo ☃"));

        string back = Encoding.UTF8.GetString(u);
        Console.WriteLine(back.Length);
        Console.WriteLine(back == "héllo ☃");
        Console.WriteLine(back[1] == 'é');
        Console.WriteLine(back[6] == '☃');

        byte[] a = Encoding.ASCII.GetBytes("abc");
        Console.WriteLine(a[0] + "," + a[2]);
        Console.WriteLine(Encoding.ASCII.GetString(new byte[] { 104, 105 }));

        byte[] uni = Encoding.Unicode.GetBytes("AB");
        Console.WriteLine(uni.Length + ":" + uni[0] + "," + uni[1] + "," + uni[2] + "," + uni[3]);
        string us = Encoding.Unicode.GetString(uni);
        Console.WriteLine(us);
        Console.WriteLine(Encoding.Unicode.GetByteCount("AB"));

        char[] chars = new char[] { 'w', 'u', 'b', 'u' };
        string fromArr = new string(chars);
        Console.WriteLine(fromArr);
        Console.WriteLine(new string('x', 3));
        Console.WriteLine(new string(chars, 1, 2));
        Console.WriteLine(fromArr.Substring(1, 2));
    }
}
