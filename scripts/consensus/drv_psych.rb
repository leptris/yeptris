# drv_psych.rb — consensus-matrix driver: Ruby's Psych (libyaml-backed).
#
# Usage: ruby drv_psych.rb <manifest> <outdir>
# Read canon.h's grammar. Psych.parse_stream yields the node tree; aliases
# are resolved through the document's anchor map (object identity, cycles
# marked C).

require "psych"

def emit(node, anchors, active, out)
  case node
  when Psych::Nodes::Scalar
    id = node.object_id
    anchors[node.anchor] = node if node.anchor && !node.anchor.empty?
    if active.key?(id)
      out << "C\n"
      return
    end
    v = node.value.b
    out << "S#{v.bytesize}\n" << v << "\n"
  when Psych::Nodes::Sequence
    id = node.object_id
    anchors[node.anchor] = node if node.anchor && !node.anchor.empty?
    return out << "C\n" if active.key?(id)
    active[id] = true
    out << "Q\n"
    node.children.each { |c| emit(c, anchors, active, out) }
    out << "QE\n"
    active.delete(id)
  when Psych::Nodes::Mapping
    id = node.object_id
    anchors[node.anchor] = node if node.anchor && !node.anchor.empty?
    return out << "C\n" if active.key?(id)
    active[id] = true
    out << "M\n"
    node.children.each { |c| emit(c, anchors, active, out) }
    out << "ME\n"
    active.delete(id)
  when Psych::Nodes::Alias
    target = anchors[node.anchor]
    if target.nil?
      out << "U\n"
    elsif active.key?(target.object_id)
      out << "C\n"
    else
      emit(target, anchors, active, out)
    end
  else
    out << "U\n"
  end
end

def parse_canon(text)
  stream = Psych.parse_stream(text)
  out = String.new(encoding: Encoding::BINARY)
  stream.children.each do |doc|
    out << "D\n"
    if doc.respond_to?(:root) && !doc.root.nil?
      emit(doc.root, {}, {}, out)
    else
      out << "S0\n\n"
    end
    out << "DE\n"
  end
  out
end

manifest, outdir = ARGV[0], ARGV[1]
abort "usage: drv_psych.rb <manifest> <outdir>" if manifest.nil? || outdir.nil?

total = accepted = rejected = 0
File.foreach(manifest) do |line|
  line = line.chomp
  next if line.empty?
  key, path = line.split("\t", 2)
  next if path.nil?
  total += 1
  begin
    raw = File.binread(path)
    text = raw.dup.force_encoding(Encoding::UTF_8)
    canon = parse_canon(text)
    File.binwrite(File.join(outdir, "#{key}.canon"), canon)
    accepted += 1
  rescue StandardError
    File.binwrite(File.join(outdir, "#{key}.reject"), "")
    rejected += 1
  end
end
warn "drv_psych: #{total} inputs (#{accepted} accept, #{rejected} reject)"
