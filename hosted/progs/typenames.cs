using System;
using System.Collections.Generic;
public class App {
  class MyClass { }
  static void Main() {
    Console.WriteLine(typeof(int).ToString());
    Console.WriteLine(typeof(App).ToString());
    Console.WriteLine(typeof(App.MyClass).ToString());
    Console.WriteLine(typeof(List<int>).ToString());
    Console.WriteLine(new MyClass().GetType().ToString());
    Console.WriteLine(new MyClass().GetType().FullName);
    Console.WriteLine(typeof(int).FullName + "|" + typeof(int).Name);
  }
}
