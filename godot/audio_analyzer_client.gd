class_name AudioAnalyzerClient
extends RefCounted

static func analyze(
	exe_path: String,
	audio_path: String,
	output_path: String = "",
	backend: String = "aubio",
	hint_bpm: float = 0.0
) -> Dictionary:
	var args: PackedStringArray = [
		"--backend", backend,
		"--input", audio_path,
		"--pretty",
	]
	if !output_path.is_empty():
		args.append_array(["--output", output_path])
	if hint_bpm > 0.0:
		args.append_array(["--hint-bpm", str(hint_bpm)])

	var output: Array[String] = []
	var exit_code: int = OS.execute(exe_path, args, output, true, false)
	if exit_code != 0:
		push_error("AudioAnalyzer failed with exit code %d:\n%s" % [exit_code, "\n".join(output)])
		return {}

	var json_text: String = FileAccess.get_file_as_string(output_path) if !output_path.is_empty() else "\n".join(output)
	var parsed: Variant = JSON.parse_string(json_text)
	if typeof(parsed) != TYPE_DICTIONARY:
		push_error("AudioAnalyzer returned invalid JSON.")
		return {}

	return parsed
