import ctypes
import os
from typing import List, NamedTuple, Sequence

import kmeans1d._core  # type: ignore


class Clustered(NamedTuple):
    clusters: List[int]
    centroids: List[float]

_DLL = ctypes.cdll.LoadLibrary(kmeans1d._core.__file__)

version_txt = os.path.join(os.path.dirname(__file__), 'version.txt')
with open(version_txt, 'r') as f:
    __version__ = f.read().strip()


def cluster(array: Sequence[float], k: int) -> Clustered:
    """
    :param array: A sequence of floats
    :param k: Number of clusters (int)
    :return: A tuple with (clusters, centroids)
    """
    if k <= 0:
        raise ValueError(f'Invalid k: {k}')
    n = len(array)
    if n == 0:
        raise ValueError(f'Invalid len(array): {n}')
    k = min(k, n)
    # The C++ code allocates k * n entries, so k * n must fit in a size_t. A size_t has
    # 8 * sizeof(c_size_t) bits (8 bits per byte), so its largest value is 2 ** bits - 1
    # (SIZE_MAX in C++).
    max_size = 2 ** (8 * ctypes.sizeof(ctypes.c_size_t)) - 1
    if k * n > max_size:
        raise ValueError(f'k * len(array) is too large: {k * n}')

    c_array = (ctypes.c_double * n)(*array)
    c_n = ctypes.c_size_t(n)
    c_k = ctypes.c_size_t(k)
    c_clusters = (ctypes.c_size_t * n)()
    c_centroids = (ctypes.c_double * k)()

    # c_k is in/out. Afterwards, it's the number of distinct centroids that have points.
    _DLL.cluster(c_array, c_n, ctypes.byref(c_k), c_clusters, c_centroids)
    clusters = list(c_clusters)
    centroids = c_centroids[:c_k.value]

    output = Clustered(clusters=clusters, centroids=centroids)

    return output
