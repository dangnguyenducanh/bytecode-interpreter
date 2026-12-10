# strbuild: same algorithm as bench/tarn/strbuild.tarn
def build_concat(n):
    s = ""
    for i in range(n):
        s = s + "x"
    return len(s)
def build_join(n):
    xs = []
    for i in range(n):
        xs.append(str(i % 100))
    return len(",".join(xs))
print(build_concat(@N_CONCAT@), build_join(@N_JOIN@))
