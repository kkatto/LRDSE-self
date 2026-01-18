import matplotlib.pyplot as plt
import numpy as np

# 替换为你 C++ 程序跑出来的真实数据！
# 这里我填的是根据算法复杂度估算的模拟数据，请务必替换！
# 每一行代表一种算法在 10 次实验中的耗时 (ms)
data = {
    'AES-CMAC':      [1.21, 1.22, 1.20, 1.21, 1.23, 1.21, 1.22, 1.21, 1.22, 1.21],
    'HMAC-SHA256':   [1.85, 1.86, 1.85, 1.84, 1.87, 1.86, 1.85, 1.86, 1.85, 1.86],
    'HMAC-SHA3-256': [2.40, 2.42, 2.41, 2.40, 2.43, 2.41, 2.42, 2.40, 2.41, 2.42],
    'HMAC-SHA512':   [2.90, 2.92, 2.91, 2.89, 2.93, 2.91, 2.90, 2.92, 2.91, 2.90],
    'HMAC-SHA3-512': [3.50, 3.52, 3.51, 3.49, 3.53, 3.51, 3.50, 3.52, 3.51, 3.53]
}

x = np.arange(1, 11)  # X轴: 实验次数 1-10

plt.figure(figsize=(8, 6))

# 定义样式，模仿你上传的图：点线图
markers = ['o', 's', '^', 'D', 'v'] # 圆圈，方块，三角，菱形，倒三角
colors = ['red', 'blue', 'green', 'purple', 'orange']

for i, (name, values) in enumerate(data.items()):
    plt.plot(x, values, 
             marker=markers[i], 
             linestyle='--',    # 虚线
             linewidth=1.5, 
             markersize=6, 
             color=colors[i],
             label=name)

# 设置网格
plt.grid(True, which='both', linestyle='--', alpha=0.7)

# 设置标签（根据你的论文语言选择中文或英文）
plt.xlabel('Experiment Round (Index)', fontsize=12, fontname='SimSun') # 实验次数
plt.ylabel('Computation Overhead (ms) / 1000 Chains', fontsize=12, fontname='SimSun') # 计算开销

# 设置Y轴范围，让图看起来更开阔
plt.ylim(0, 4.0)

# 图例
plt.legend(loc='best', frameon=True, shadow=True)

# 保存
plt.tight_layout()
plt.savefig('experiment_result.png', dpi=300)
plt.show()