using System;
using System.IO;
using System.IO.Pipes;
using System.Text;
using System.Threading;
using MelonLoader;

// Named "eac-emu" because MelonLoader prints the assembly name as the section, which is
// what produces "[time] [eac-emu] message". The message itself no longer repeats the tag.
[assembly: MelonInfo(typeof(EacEmuLogBridge.Bridge), "eac-emu", "1.0.0", "scr4pmechanic")]
[assembly: MelonGame("VRChat", "VRChat")]

namespace EacEmuLogBridge
{
	/// <summary>
	/// Carries the emulator's records into MelonLoader's log.
	///
	/// The emulator connects to a per-process pipe and pushes framed records; this side
	/// only decodes and hands them to MelonLogger. Nothing here touches Il2Cpp, which is
	/// what the old in-process reflection did and why it kept failing on 0.7: MelonLoader
	/// hosts its own runtime, so its logger never appears in the Il2Cpp domain.
	/// </summary>
	public sealed class Bridge : MelonPlugin
	{
		private const string Greeting = "EACEMU1\n";
		private const int HeaderSize = 6;
		private const int MaxFrame = 1 << 20;

		private Thread _worker;
		private volatile bool _stopping;

		public override void OnInitializeMelon()
		{
			_worker = new Thread(Run) { IsBackground = true, Name = "eac-emu log bridge" };
			_worker.Start();
		}

		public override void OnDeinitializeMelon()
		{
			_stopping = true;
			try { _worker?.Join(1000); }
			catch { /* nothing useful to do while unloading */ }
		}

		private void Run()
		{
			// The emulator derives the same name from its own process id.
			string pipeName = "eac-emu-log-" + Environment.ProcessId;

			while (!_stopping)
			{
				try
				{
					using (var server = new NamedPipeServerStream(
						pipeName, PipeDirection.In, 1, PipeTransmissionMode.Byte, PipeOptions.None))
					{
						server.WaitForConnection();
						Pump(server);
					}
				}
				catch (Exception error)
				{
					if (_stopping)
					{
						return;
					}

					MelonLogger.Warning("log bridge: " + error.Message);
					Thread.Sleep(500);
				}
			}
		}

		private void Pump(Stream stream)
		{
			var greeting = new byte[Greeting.Length];
			if (!ReadExactly(stream, greeting, greeting.Length))
			{
				return;
			}

			if (Encoding.ASCII.GetString(greeting) != Greeting)
			{
				MelonLogger.Warning("log bridge: unexpected greeting, dropping the connection");
				return;
			}

			var header = new byte[HeaderSize];
			while (!_stopping)
			{
				if (!ReadExactly(stream, header, HeaderSize))
				{
					return;
				}

				int length = BitConverter.ToInt32(header, 0);
				int level = header[4];
				int nameLength = header[5];

				// `length` counts the severity and name-length bytes, which the header read
				// has already consumed. Reading `length` here instead of `length - 2` ate two
				// bytes of the following frame on every record and walked the stream out of
				// step, which is what the "bad frame length" warnings were.
				int payload = length - 2;

				if (length < 2 || length > MaxFrame || nameLength > payload)
				{
					MelonLogger.Warning("log bridge: bad frame length " + length);
					return;
				}

				var body = new byte[payload];
				if (!ReadExactly(stream, body, payload))
				{
					return;
				}

				string function = Encoding.UTF8.GetString(body, 0, nameLength);
				string message = Encoding.UTF8.GetString(body, nameLength, payload - nameLength).TrimEnd('\n');
				string line = "[" + function + "] " + message;

				switch (level)
				{
					case 1:
						MelonLogger.Warning(line);
						break;
					case 2:
						MelonLogger.Error(line);
						break;
					default:
						MelonLogger.Msg(line);
						break;
				}
			}
		}

		// Stream.ReadExactly only exists from .NET 7 and the loader here runs net6.
		private static bool ReadExactly(Stream stream, byte[] buffer, int count)
		{
			int read = 0;
			while (read < count)
			{
				int got = stream.Read(buffer, read, count - read);
				if (got <= 0)
				{
					return false;
				}

				read += got;
			}

			return true;
		}
	}
}